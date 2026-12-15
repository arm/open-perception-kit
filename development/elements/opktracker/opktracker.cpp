/*
 * SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "gst/PropertyGuard.h"
#include "gst/ResultInvalidationEvent.h"

#include "Tracker.h"
#include "opk/InputBindings.h"
#include <map>

#include "gst/DetectionFilterControl.h"
#include <array>
#include <gst/FrameResultsMeta.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "Log.h"
#include "gst/Tools.h"

#ifndef PACKAGE
#define PACKAGE "opk-elements"
#endif

G_BEGIN_DECLS

#define GST_TYPE_OPKTRACKER (gst_opktracker_get_type())
G_DECLARE_FINAL_TYPE(GstOpkTracker, gst_opktracker, GST, OPKTRACKER, GstBaseTransform)

struct _GstOpkTracker {
    GstBaseTransform parent;

    GstVideoInfo videoInfo;

    gchar *inputProducers;
    gchar *filterScript;
    gchar *filterParams;
    gboolean useEmbeddings;
    gchar *embeddingSpaceId;
    gchar *embeddingProducerId;
    gfloat embeddingWeight;
    gfloat minCosineSimilarity;
    gfloat reidReassociateThreshold;
    gfloat dormantTrackHistorySeconds;
    gfloat iouThreshold;
    gint maxMissedFrames;
    gint minHitsToConfirm;
    gboolean appendIdentityIdToText;
    gfloat traceHistorySeconds;
    gfloat kalmanDtFallback;
    gboolean kalmanDtForceFallback;
    gboolean kalmanDtFallbackActive;
    gfloat kalmanInitialCovariancePos;
    gfloat kalmanInitialCovarianceVel;
    gfloat kalmanProcessNoisePos;
    gfloat kalmanProcessNoiseVel;
    gfloat kalmanMeasurementNoisePos;
    gboolean useKalman;
    gboolean emitPredictedDetections;
    gboolean emitTrace;
    gchar *associationMode;

    gchar *inferId;

    struct Members;
    Members *runtimeMembers;
    opk::FiltersSnapshot runtimeFilterUpdates;
};

G_END_DECLS

struct _GstOpkTracker::Members {
    opk::tracker::Tracker tracker;
    // Stream-serialized delivery state; flushing must not discard an undelivered reset.
    std::vector<opk::OutputReference> pendingInvalidation{};
    struct FilterDependency {
        bool affectsInputs = false;
        bool pending = false;
        bool declared = false;
    };
    // Updated only by serialized invalidation/stream events and buffer processing.
    std::map<std::string, FilterDependency> filterDependencies{};
    opk::FilterSourceMap filterSourceDeclarations{};
};

G_DEFINE_TYPE(GstOpkTracker, gst_opktracker, GST_TYPE_BASE_TRANSFORM)

namespace {

constexpr auto defaultFilterParams = "{}";

enum class PropertyId : guint {
    Reserved = 0,
    InputProducers,
    UseEmbeddings,
    EmbeddingSpaceId,
    EmbeddingProducerId,
    EmbeddingWeight,
    MinCosineSimilarity,
    ReidReassociateThreshold,
    DormantTrackHistorySeconds,
    IouThreshold,
    MaxMissedFrames,
    MinHitsToConfirm,
    AppendTrackIdToText,
    TraceHistorySeconds,
    KalmanDtFallback,
    KalmanDtForceFallback,
    KalmanInitialCovariancePos,
    KalmanInitialCovarianceVel,
    KalmanProcessNoisePos,
    KalmanProcessNoiseVel,
    KalmanMeasurementNoisePos,
    UseKalman,
    EmitPredictedDetections,
    EmitTrace,
    AssociationMode,
    InferId,
    FilterScript,
    FilterParams,
    MembersSupportingDetectionFilter,
};

} // namespace

static opk::tracker::AssociationMode associationModeFromString(const gchar *modeText) {
    if (modeText == nullptr) {
        return opk::tracker::Defaults::associationMode;
    }

    const std::string mode = modeText;
    if (mode == "iou") {
        return opk::tracker::AssociationMode::Iou;
    }
    if (mode == "embedding") {
        return opk::tracker::AssociationMode::Embedding;
    }
    return opk::tracker::AssociationMode::Hybrid;
}

static const gchar *associationModeToString(opk::tracker::AssociationMode mode) {
    switch (mode) {
    case opk::tracker::AssociationMode::Iou:
        return "iou";
    case opk::tracker::AssociationMode::Embedding:
        return "embedding";
    case opk::tracker::AssociationMode::Hybrid:
        return "hybrid";
    }

    return "hybrid";
}

static const gchar *gst_opktracker_get_effective_inferId(const GstOpkTracker *self) {
    /* If user provided infer-id property, prefer it */
    if (self->inferId && self->inferId[0] != '\0')
        return self->inferId;

    /* Fallback to element name (always exists) */
    return GST_OBJECT_NAME(GST_ELEMENT(self));
}

static opk::tracker::Config trackerConfigFromElement(GstOpkTracker *const self) {
    g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
    opk::tracker::Config config;
    config.inputProducers =
        opk::parseProducerIds(self->inputProducers).value_or(std::vector<std::string>{});
    config.useEmbeddings = self->useEmbeddings;
    config.embeddingSpaceId =
        self->embeddingSpaceId ? self->embeddingSpaceId : opk::tracker::Defaults::embeddingSpaceId;
    config.embeddingProducerId = self->embeddingProducerId
                                     ? self->embeddingProducerId
                                     : opk::tracker::Defaults::embeddingProducerId;
    config.embeddingWeight = self->embeddingWeight;
    config.minCosineSimilarity = self->minCosineSimilarity;
    config.reidReassociateThreshold = self->reidReassociateThreshold;
    config.dormantTrackHistorySeconds = self->dormantTrackHistorySeconds;
    config.iouThreshold = self->iouThreshold;
    config.maxMissedFrames = self->maxMissedFrames;
    config.minHitsToConfirm = self->minHitsToConfirm;
    config.appendIdentityIdToText = self->appendIdentityIdToText;
    config.traceHistorySeconds = self->traceHistorySeconds;
    config.kalmanDtFallback = self->kalmanDtFallback;
    config.kalmanDtForceFallback = self->kalmanDtForceFallback;
    config.kalmanInitialCovariancePos = self->kalmanInitialCovariancePos;
    config.kalmanInitialCovarianceVel = self->kalmanInitialCovarianceVel;
    config.kalmanProcessNoisePos = self->kalmanProcessNoisePos;
    config.kalmanProcessNoiseVel = self->kalmanProcessNoiseVel;
    config.kalmanMeasurementNoisePos = self->kalmanMeasurementNoisePos;
    config.useKalman = self->useKalman;
    config.emitPredictedDetections = self->emitPredictedDetections;
    config.emitTrace = self->emitTrace;
    config.associationMode = associationModeFromString(self->associationMode);
    config.runtimeFilterUpdates = self->runtimeFilterUpdates;
    config.inferId = gst_opktracker_get_effective_inferId(self);
    config.producerInstanceId = GST_OBJECT_NAME(GST_ELEMENT(self));
    return config;
}

static gboolean gst_opktracker_start(GstBaseTransform *selfInParentType) {
    auto *self = reinterpret_cast<GstOpkTracker *>(selfInParentType);

    std::string filterScript;
    std::string filterParams;
    {
        g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
        const bool filterSetAtRuntime =
            self->runtimeFilterUpdates && self->runtimeFilterUpdates->contains("input");
        if (!filterSetAtRuntime && self->filterScript) {
            filterScript = self->filterScript;
            filterParams = self->filterParams ? self->filterParams : defaultFilterParams;
        }
    }
    opk::DetectionFilter configuredFilter;
    if (!filterScript.empty()) {
        auto loadedFilter = opk::loadDetectionFilter(filterScript, filterParams);
        if (!loadedFilter) {
            GST_ELEMENT_ERROR(self,
                              RESOURCE,
                              SETTINGS,
                              ("Failed to load tracker filter '%s': %s",
                               filterScript.c_str(),
                               loadedFilter.error().info.c_str()),
                              (nullptr));
            return FALSE;
        }
        configuredFilter = std::move(*loadedFilter);
    }
    self->runtimeMembers =
        new GstOpkTracker::Members{opk::tracker::Tracker(std::move(configuredFilter))};
    self->kalmanDtFallbackActive = FALSE;
    gst_video_info_init(&self->videoInfo);

    return TRUE;
}

static gboolean gst_opktracker_stop(GstBaseTransform *selfInParentType) {
    auto *self = reinterpret_cast<GstOpkTracker *>(selfInParentType);
    delete self->runtimeMembers;
    self->runtimeMembers = nullptr;
    return TRUE;
}

static bool gst_opktracker_is_supported_format(GstVideoFormat format) noexcept {
    switch (format) {
    case GST_VIDEO_FORMAT_BGRA:
    case GST_VIDEO_FORMAT_RGB:
    case GST_VIDEO_FORMAT_I420:
    case GST_VIDEO_FORMAT_NV12:
    case GST_VIDEO_FORMAT_YUY2:
        return true;
    default:
        return false;
    }
}

static void gst_opktracker_reset_history(GstOpkTracker *const self,
                                         const opk::tracker::Config &config,
                                         std::vector<opk::OutputReference> &affected) {
    self->runtimeMembers->tracker.reset();
    self->kalmanDtFallbackActive = FALSE;
    const auto producer = opk::producerInstanceId(config.inferId, config.producerInstanceId);
    opk::result_invalidation_event::append(
        affected,
        {opk::outputCapability<open_perception_kit::metadata::ObjectTracksT>().payloadType,
         producer});
    opk::result_invalidation_event::append(
        affected,
        {opk::outputCapability<open_perception_kit::metadata::TrackTracesT>().payloadType,
         producer});
    if (self->runtimeMembers->tracker.effectiveFilter(config).filter) {
        auto &sources =
            self->runtimeMembers->filterSourceDeclarations[opk::tracker::filterProducerId(config)];
        sources.clear();
        for (const auto &input : config.inputProducers)
            sources.push_back(
                {opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType,
                 input});
        opk::result_invalidation_event::append(
            affected,
            {opk::outputCapability<open_perception_kit::metadata::FilteredDetectionsT>()
                 .payloadType,
             opk::tracker::filterProducerId(config)});
    }
    // This reset accounts for every earlier change, including unresolved filters.
    for (auto &[id, dependency] : self->runtimeMembers->filterDependencies)
        dependency.pending = false;
}

static GstOpkTracker::Members::FilterDependency *
gst_opktracker_filter_dependency(GstOpkTracker *const self, const std::string &producer) {
    auto &dependencies = self->runtimeMembers->filterDependencies;
    const auto existing = dependencies.find(producer);
    if (existing != dependencies.end())
        return &existing->second;
    // Match the sticky-invalidation address budget without evicting pending work.
    if (dependencies.size() >= opk::MaxInvalidationAddresses) {
        GST_ELEMENT_ERROR(self,
                          RESOURCE,
                          FAILED,
                          ("Tracker filter dependency limit exceeded (4096); restart the stream"),
                          (nullptr));
        return nullptr;
    }
    return &dependencies.try_emplace(producer).first->second;
}

static bool gst_opktracker_observe_filters(GstOpkTracker *const self,
                                           const open_perception_kit::FrameResults &results,
                                           const opk::tracker::Config &config) {
    const auto boxes =
        opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType;
    bool valid = true;
    bool reset = false;
    results.for_each<open_perception_kit::metadata::FilteredDetectionsT>([&](const auto &record) {
        if (!valid || record.source_payload_type != boxes ||
            std::ranges::find(config.inputProducers, record.source_producer) ==
                config.inputProducers.end() ||
            !record.layer || !record.layer->producer || record.layer->producer->instance_id.empty())
            return;
        auto *const dependency =
            gst_opktracker_filter_dependency(self, record.layer->producer->instance_id);
        if (!dependency) {
            valid = false;
            return;
        }
        if (dependency->declared)
            return;
        dependency->affectsInputs = true;
        reset |= dependency->pending;
    });
    if (valid && reset)
        gst_opktracker_reset_history(self, config, self->runtimeMembers->pendingInvalidation);
    return valid;
}

static gboolean
gst_opktracker_set_caps(GstBaseTransform *selfInParentType, GstCaps *inCaps, GstCaps *outCaps) {
    auto *self = reinterpret_cast<GstOpkTracker *>(selfInParentType);
    (void)outCaps;

    GstVideoInfo videoInfo;
    if (!gst_video_info_from_caps(&videoInfo, inCaps)) {
        GST_ERROR_OBJECT(self, "Failed to parse input caps");
        return FALSE;
    }

    if (!gst_opktracker_is_supported_format(GST_VIDEO_INFO_FORMAT(&videoInfo))) {
        GST_ERROR_OBJECT(self, "Unsupported format (expected BGRA, RGB, I420, NV12, or YUY2)");
        return FALSE;
    }

    if (self->runtimeMembers &&
        GST_VIDEO_INFO_FORMAT(&self->videoInfo) != GST_VIDEO_FORMAT_UNKNOWN &&
        !gst::Tools::videoInfoIsEqual(self->videoInfo, videoInfo)) {
        gst_opktracker_reset_history(
            self, trackerConfigFromElement(self), self->runtimeMembers->pendingInvalidation);
    }
    self->videoInfo = videoInfo;
    return TRUE;
}

static GstFlowReturn gst_opktracker_publish_invalidation(GstOpkTracker *const self) {
    auto &pending = self->runtimeMembers->pendingInvalidation;
    if (pending.empty())
        return GST_FLOW_OK;
    if (!opk::result_invalidation_event::publish(GST_BASE_TRANSFORM_SRC_PAD(self),
                                                 pending,
                                                 self->runtimeMembers->filterSourceDeclarations)) {
        if (gst::Tools::padIsFlushing(GST_BASE_TRANSFORM_SRC_PAD(self)) ||
            gst::Tools::padIsFlushing(GST_BASE_TRANSFORM_SINK_PAD(self)))
            return GST_FLOW_FLUSHING;
        GST_ELEMENT_ERROR(
            self, STREAM, FAILED, ("Failed to deliver result invalidation"), (nullptr));
        return GST_FLOW_ERROR;
    }
    pending.clear(); // GstPad now owns replay and the buffer barrier.
    return GST_FLOW_OK;
}

static gboolean gst_opktracker_sink_event(GstBaseTransform *const base, GstEvent *event) {
    auto *const self = GST_OPKTRACKER(base);
    if (opk::result_invalidation_event::matches(event)) {
        auto affected =
            opk::result_requirement_event::readOutputs(gst_event_get_structure(event), "outputs");
        if (affected.empty()) {
            gst_event_unref(event);
            GST_ELEMENT_ERROR(
                self, STREAM, FAILED, ("Invalid result invalidation event"), (nullptr));
            return FALSE;
        }
        const auto config = trackerConfigFromElement(self);
        const auto boxes =
            opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType;
        const auto embeddings =
            opk::outputCapability<open_perception_kit::metadata::ObjectEmbeddingsT>().payloadType;
        bool reset = std::ranges::any_of(affected, [&](const auto &output) {
            return (output.payloadType == boxes &&
                    std::ranges::find(config.inputProducers, output.producerId) !=
                        config.inputProducers.end()) ||
                   (output.payloadType == embeddings &&
                    output.producerId == config.embeddingProducerId);
        });
        if (self->runtimeMembers) {
            opk::FilterSourceMap declarations;
            try {
                declarations = opk::result_invalidation_event::readFilterSources(
                    gst_event_get_structure(event));
            } catch (const std::exception &error) {
                gst_event_unref(event);
                GST_ELEMENT_ERROR(self, STREAM, FAILED, ("%s", error.what()), (nullptr));
                return FALSE;
            }
            const auto filtered =
                opk::outputCapability<open_perception_kit::metadata::FilteredDetectionsT>()
                    .payloadType;
            for (const auto &output : affected) {
                if (output.payloadType != filtered)
                    continue;
                auto *const dependency = gst_opktracker_filter_dependency(self, output.producerId);
                if (!dependency) {
                    gst_event_unref(event);
                    return FALSE;
                }
                reset |= dependency->affectsInputs;
                const auto declared = declarations.find(output.producerId);
                dependency->affectsInputs = false;
                dependency->declared = declared != declarations.end();
                dependency->pending =
                    !dependency->declared && self->runtimeMembers->tracker.hasHistory();
                self->runtimeMembers->filterSourceDeclarations.erase(output.producerId);
                if (dependency->declared) {
                    self->runtimeMembers->filterSourceDeclarations.emplace(output.producerId,
                                                                           declared->second);
                    dependency->affectsInputs =
                        std::ranges::any_of(declared->second, [&](const auto &source) {
                            return source.payloadType == boxes &&
                                   std::ranges::find(config.inputProducers, source.producerId) !=
                                       config.inputProducers.end();
                        });
                    reset |= dependency->affectsInputs;
                }
            }
        }
        if (reset && self->runtimeMembers) {
            gst_opktracker_reset_history(self, config, affected);
        }
        if (self->runtimeMembers) {
            for (const auto &output : affected)
                opk::result_invalidation_event::append(self->runtimeMembers->pendingInvalidation,
                                                       output);
            gst_event_unref(event);
            return gst_opktracker_publish_invalidation(self) == GST_FLOW_OK;
        }
    }
    const auto type = GST_EVENT_TYPE(event);
    const auto forwarded =
        GST_BASE_TRANSFORM_CLASS(gst_opktracker_parent_class)->sink_event(base, event);
    if (forwarded && self->runtimeMembers &&
        (type == GST_EVENT_STREAM_START || type == GST_EVENT_FLUSH_STOP)) {
        // These events are stream-serialized. FLUSH_START may race with processing;
        // leave history and undelivered addresses alone until FLUSH_STOP completes.
        if (type == GST_EVENT_STREAM_START) {
            self->runtimeMembers->filterDependencies.clear();
            self->runtimeMembers->filterSourceDeclarations.clear();
        }
        gst_opktracker_reset_history(
            self, trackerConfigFromElement(self), self->runtimeMembers->pendingInvalidation);
    }
    return forwarded;
}

static GstFlowReturn gst_opktracker_transform_ip(GstBaseTransform *selfInParentType,
                                                 GstBuffer *buffer) {
    auto *self = reinterpret_cast<GstOpkTracker *>(selfInParentType);

    try {
        if (!self->runtimeMembers) {
            GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Missing tracker runtime"), (nullptr));
            return GST_FLOW_ERROR;
        }

        const auto config = trackerConfigFromElement(self);
        // A keep-all filter may never have published a record before its change.
        // Resolve such pending addresses from this frame before advancing history.
        if (const auto results = opk::FrameResultsMeta::read(buffer);
            results && !gst_opktracker_observe_filters(self, *results, config))
            return GST_FLOW_ERROR;

        // Publish before preparing data; GstPad prevents the following buffer
        // from passing an undelivered sticky invalidation, including across queues.
        if (const auto delivered = gst_opktracker_publish_invalidation(self);
            delivered != GST_FLOW_OK)
            return delivered;

        if (!opk::FrameResultsMeta::has(buffer) && !opk::FrameResultsMeta::add(buffer)) {
            GST_ELEMENT_ERROR(
                self, RESOURCE, FAILED, ("Failed to attach FrameResultsMeta"), (nullptr));
            return GST_FLOW_ERROR;
        }

        const GstClockTime runningTime = GST_BUFFER_PTS_IS_VALID(buffer)
                                             ? gst_segment_to_running_time(&self->parent.segment,
                                                                           GST_FORMAT_TIME,
                                                                           GST_BUFFER_PTS(buffer))
                                             : GST_CLOCK_TIME_NONE;
        const auto runningTimeMs = GST_CLOCK_TIME_IS_VALID(runningTime)
                                       ? std::optional<uint64_t>{GST_TIME_AS_MSECONDS(runningTime)}
                                       : std::nullopt;
        const auto result = opk::FrameResultsMeta::mutate<opk::Result<void>>(
            buffer, [self, &config, runningTimeMs](auto &frameResults) {
                return self->runtimeMembers->tracker.process(frameResults, config, runningTimeMs);
            });
        const auto *const trackingResult = std::get_if<opk::Result<void>>(&result);
        if (!trackingResult) {
            GST_ELEMENT_ERROR(
                self, RESOURCE, FAILED, ("Failed to update tracker metadata"), (nullptr));
            return GST_FLOW_ERROR;
        }
        if (!trackingResult->has_value()) {
            GST_ELEMENT_ERROR(
                self, STREAM, FAILED, ("%s", trackingResult->error().info.c_str()), (nullptr));
            return GST_FLOW_ERROR;
        }
        const auto &kalmanDeltaTime = self->runtimeMembers->tracker.kalmanDeltaTimeTracking();
        if (kalmanDeltaTime.usesFallback() && !self->kalmanDtFallbackActive) {
            GST_DEBUG_OBJECT(self,
                             "Using fallback Kalman dt %.6f seconds (%s)",
                             kalmanDeltaTime.effectiveKalmanDt(),
                             kalmanDeltaTime.fallbackForced() ? "forced"
                                                              : "missing or invalid running time");
            opk::log::warning("[opktracker] Using fallback Kalman dt={} seconds ({})\n",
                              kalmanDeltaTime.effectiveKalmanDt(),
                              kalmanDeltaTime.fallbackForced() ? "forced"
                                                               : "missing or invalid running time");
        }
        self->kalmanDtFallbackActive = kalmanDeltaTime.usesFallback();
        return GST_FLOW_OK;
    } catch (const std::exception &error) {
        GST_ELEMENT_ERROR(
            self, RESOURCE, FAILED, ("Failed to process buffer: %s", error.what()), (nullptr));
        return GST_FLOW_ERROR;
    }
}

static void gst_opktracker_set_property(GObject *selfInParentType,
                                        guint propertyId,
                                        const GValue *value,
                                        GParamSpec *propertySpec) {
    auto *self = reinterpret_cast<GstOpkTracker *>(selfInParentType);
    // Release the superseded Python callback after the state and object locks.
    opk::FiltersSnapshot supersededRuntimeFilter;
    const gst::PropertyGuard propertyGuard(GST_ELEMENT(self), propertySpec);
    if (!propertyGuard.isChangeAllowed())
        return;
    if (propertyId == static_cast<guint>(PropertyId::AssociationMode)) {
        if (const gchar *const mode = g_value_get_string(value);
            mode && g_strcmp0(mode, "iou") != 0 && g_strcmp0(mode, "embedding") != 0 &&
            g_strcmp0(mode, "hybrid") != 0) {
            GST_ELEMENT_WARNING(self,
                                RESOURCE,
                                SETTINGS,
                                ("association-mode must be iou, embedding, or hybrid"),
                                ("The previous value is unchanged"));
            return;
        }
    }
    g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
    switch (static_cast<PropertyId>(propertyId)) {
    case PropertyId::FilterScript:
        g_free(self->filterScript);
        self->filterScript = g_value_dup_string(value);
        supersededRuntimeFilter = std::move(self->runtimeFilterUpdates);
        break;
    case PropertyId::FilterParams:
        g_free(self->filterParams);
        self->filterParams = g_value_dup_string(value);
        supersededRuntimeFilter = std::move(self->runtimeFilterUpdates);
        break;
    case PropertyId::InputProducers: {
        const auto *const requested = g_value_get_string(value);
        if (!opk::parseProducerIds(requested)) {
            GST_WARNING_OBJECT(self,
                               "input-producers must be a JSON array of distinct producer IDs; "
                               "previous value unchanged");
            break;
        }
        g_free(self->inputProducers);
        self->inputProducers = g_strdup(requested ? requested : "[]");
        break;
    }
    case PropertyId::UseEmbeddings:
        self->useEmbeddings = g_value_get_boolean(value);
        break;
    case PropertyId::EmbeddingSpaceId: {
        const auto *const requested = g_value_get_string(value);
        g_free(self->embeddingSpaceId);
        self->embeddingSpaceId =
            g_strdup(requested ? requested : opk::tracker::Defaults::embeddingSpaceId);
        break;
    }
    case PropertyId::EmbeddingProducerId: {
        const auto *const requested = g_value_get_string(value);
        g_free(self->embeddingProducerId);
        self->embeddingProducerId =
            g_strdup(requested ? requested : opk::tracker::Defaults::embeddingProducerId);
        break;
    }
    case PropertyId::EmbeddingWeight:
        self->embeddingWeight = g_value_get_float(value);
        break;
    case PropertyId::MinCosineSimilarity:
        self->minCosineSimilarity = g_value_get_float(value);
        break;
    case PropertyId::ReidReassociateThreshold:
        self->reidReassociateThreshold = g_value_get_float(value);
        break;
    case PropertyId::DormantTrackHistorySeconds:
        self->dormantTrackHistorySeconds = g_value_get_float(value);
        break;
    case PropertyId::IouThreshold:
        self->iouThreshold = g_value_get_float(value);
        break;
    case PropertyId::MaxMissedFrames:
        self->maxMissedFrames = g_value_get_int(value);
        break;
    case PropertyId::MinHitsToConfirm:
        self->minHitsToConfirm = g_value_get_int(value);
        break;
    case PropertyId::AppendTrackIdToText:
        self->appendIdentityIdToText = g_value_get_boolean(value);
        break;
    case PropertyId::TraceHistorySeconds:
        self->traceHistorySeconds = g_value_get_float(value);
        break;
    case PropertyId::KalmanDtFallback:
        self->kalmanDtFallback = g_value_get_float(value);
        break;
    case PropertyId::KalmanDtForceFallback:
        self->kalmanDtForceFallback = g_value_get_boolean(value);
        break;
    case PropertyId::KalmanInitialCovariancePos:
        self->kalmanInitialCovariancePos = g_value_get_float(value);
        break;
    case PropertyId::KalmanInitialCovarianceVel:
        self->kalmanInitialCovarianceVel = g_value_get_float(value);
        break;
    case PropertyId::KalmanProcessNoisePos:
        self->kalmanProcessNoisePos = g_value_get_float(value);
        break;
    case PropertyId::KalmanProcessNoiseVel:
        self->kalmanProcessNoiseVel = g_value_get_float(value);
        break;
    case PropertyId::KalmanMeasurementNoisePos:
        self->kalmanMeasurementNoisePos = g_value_get_float(value);
        break;
    case PropertyId::UseKalman:
        self->useKalman = g_value_get_boolean(value);
        break;
    case PropertyId::EmitPredictedDetections:
        self->emitPredictedDetections = g_value_get_boolean(value);
        break;
    case PropertyId::EmitTrace:
        self->emitTrace = g_value_get_boolean(value);
        break;
    case PropertyId::AssociationMode: {
        const auto *const requestedAssociationMode = g_value_get_string(value);
        g_free(self->associationMode);
        self->associationMode =
            g_strdup(requestedAssociationMode
                         ? requestedAssociationMode
                         : associationModeToString(opk::tracker::Defaults::associationMode));
        break;
    }
    case PropertyId::InferId:
        g_free(self->inferId);
        self->inferId = g_value_dup_string(value);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(selfInParentType, propertyId, propertySpec);
    }
}

static void gst_opktracker_get_property(GObject *selfInParentType,
                                        guint propertyId,
                                        GValue *value,
                                        GParamSpec *propertySpec) {
    auto *self = reinterpret_cast<GstOpkTracker *>(selfInParentType);
    g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
    switch (static_cast<PropertyId>(propertyId)) {
    case PropertyId::MembersSupportingDetectionFilter: {
        static constexpr std::array members{"input", static_cast<const char *>(nullptr)};
        g_value_set_static_boxed(value, static_cast<gconstpointer>(members.data()));
        break;
    }
    case PropertyId::FilterScript:
        g_value_set_string(value, self->filterScript);
        break;
    case PropertyId::FilterParams:
        g_value_set_string(value, self->filterParams);
        break;
    case PropertyId::InputProducers:
        g_value_set_string(value, self->inputProducers);
        break;
    case PropertyId::UseEmbeddings:
        g_value_set_boolean(value, self->useEmbeddings);
        break;
    case PropertyId::EmbeddingSpaceId:
        g_value_set_string(value, self->embeddingSpaceId);
        break;
    case PropertyId::EmbeddingProducerId:
        g_value_set_string(value, self->embeddingProducerId);
        break;
    case PropertyId::EmbeddingWeight:
        g_value_set_float(value, self->embeddingWeight);
        break;
    case PropertyId::MinCosineSimilarity:
        g_value_set_float(value, self->minCosineSimilarity);
        break;
    case PropertyId::ReidReassociateThreshold:
        g_value_set_float(value, self->reidReassociateThreshold);
        break;
    case PropertyId::DormantTrackHistorySeconds:
        g_value_set_float(value, self->dormantTrackHistorySeconds);
        break;
    case PropertyId::IouThreshold:
        g_value_set_float(value, self->iouThreshold);
        break;
    case PropertyId::MaxMissedFrames:
        g_value_set_int(value, self->maxMissedFrames);
        break;
    case PropertyId::MinHitsToConfirm:
        g_value_set_int(value, self->minHitsToConfirm);
        break;
    case PropertyId::AppendTrackIdToText:
        g_value_set_boolean(value, self->appendIdentityIdToText);
        break;
    case PropertyId::TraceHistorySeconds:
        g_value_set_float(value, self->traceHistorySeconds);
        break;
    case PropertyId::KalmanDtFallback:
        g_value_set_float(value, self->kalmanDtFallback);
        break;
    case PropertyId::KalmanDtForceFallback:
        g_value_set_boolean(value, self->kalmanDtForceFallback);
        break;
    case PropertyId::KalmanInitialCovariancePos:
        g_value_set_float(value, self->kalmanInitialCovariancePos);
        break;
    case PropertyId::KalmanInitialCovarianceVel:
        g_value_set_float(value, self->kalmanInitialCovarianceVel);
        break;
    case PropertyId::KalmanProcessNoisePos:
        g_value_set_float(value, self->kalmanProcessNoisePos);
        break;
    case PropertyId::KalmanProcessNoiseVel:
        g_value_set_float(value, self->kalmanProcessNoiseVel);
        break;
    case PropertyId::KalmanMeasurementNoisePos:
        g_value_set_float(value, self->kalmanMeasurementNoisePos);
        break;
    case PropertyId::UseKalman:
        g_value_set_boolean(value, self->useKalman);
        break;
    case PropertyId::EmitPredictedDetections:
        g_value_set_boolean(value, self->emitPredictedDetections);
        break;
    case PropertyId::EmitTrace:
        g_value_set_boolean(value, self->emitTrace);
        break;
    case PropertyId::AssociationMode:
        g_value_set_string(value, self->associationMode);
        break;
    case PropertyId::InferId:
        g_value_set_string(value, gst_opktracker_get_effective_inferId(self));
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(selfInParentType, propertyId, propertySpec);
    }
}

static void gst_opktracker_finalize(GObject *selfInParentType) {
    auto *self = reinterpret_cast<GstOpkTracker *>(selfInParentType);

    g_free(self->filterScript);
    g_free(self->filterParams);
    g_free(self->inputProducers);
    self->inputProducers = nullptr;

    g_free(self->embeddingSpaceId);
    self->embeddingSpaceId = nullptr;
    g_free(self->embeddingProducerId);
    self->embeddingProducerId = nullptr;

    g_free(self->associationMode);
    self->associationMode = nullptr;

    g_free(self->inferId);
    self->inferId = nullptr;

    std::destroy_at(&self->runtimeFilterUpdates);
    delete self->runtimeMembers;
    self->runtimeMembers = nullptr;

    G_OBJECT_CLASS(gst_opktracker_parent_class)->finalize(selfInParentType);
}

static gchar *gst_opktracker_set_detection_filter(GstOpkTracker *self,
                                                  const gchar *memberId,
                                                  const gchar *filterScript,
                                                  const gchar *parameters) {
    if (g_strcmp0(memberId, "input") != 0)
        return g_strdup("The tracker filter member is input");
    return opk::setDetectionFilter(
        GST_OBJECT(self), self->runtimeFilterUpdates, memberId, filterScript, parameters);
}

static void gst_opktracker_class_init(GstOpkTrackerClass *trackerClass) {
    GObjectClass *objectClass = G_OBJECT_CLASS(trackerClass);
    GstElementClass *elementClass = GST_ELEMENT_CLASS(trackerClass);
    GstBaseTransformClass *baseTransformClass = GST_BASE_TRANSFORM_CLASS(trackerClass);

    objectClass->set_property = gst_opktracker_set_property;
    objectClass->get_property = gst_opktracker_get_property;
    objectClass->finalize = gst_opktracker_finalize;

    opk::registerDetectionFilterControls(
        objectClass,
        static_cast<guint>(PropertyId::MembersSupportingDetectionFilter),
        G_CALLBACK(gst_opktracker_set_detection_filter));

    const auto startupFilterFlags = static_cast<GParamFlags>(
        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY);
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::FilterScript),
        g_param_spec_string(
            "filter-script",
            "Filter script",
            "Python detection filter loaded before tracker association. Set in NULL or READY",
            nullptr,
            startupFilterFlags));
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::FilterParams),
        g_param_spec_string(
            "filter-params",
            "Filter parameters",
            "JSON keyword arguments for the startup detection filter. Set in NULL or READY",
            defaultFilterParams,
            startupFilterFlags));
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::InputProducers),
        g_param_spec_string(
            "input-producers",
            "Input producers",
            "JSON array of concrete BoxDetections producer IDs; an empty list is unconnected"
            "; Set in NULL or READY; restart via READY resets tracking history for changed "
            "identity/input connections",
            "[]",
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_READY)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::UseEmbeddings),
        g_param_spec_boolean("use-embeddings",
                             "Use embeddings",
                             "Enable ReID embedding-based association"
                             "; Changeable while playing; applied to subsequent frames",
                             opk::tracker::Defaults::useEmbeddings,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::EmbeddingSpaceId),
        g_param_spec_string(
            "embedding-space-id",
            "Embedding space ID",
            "Declared embedding space to select; empty accepts only an unambiguous candidate per "
            "subject"
            "; Set in NULL or READY; restart via READY resets tracking history for changed "
            "identity/content",
            opk::tracker::Defaults::embeddingSpaceId,
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_READY)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::EmbeddingProducerId),
        g_param_spec_string(
            "embedding-producer-id",
            "Embedding producer ID",
            "Optional exact producer instance ID filter; duplicates remain ambiguous"
            "; Set in NULL or READY; restart resets tracking history",
            opk::tracker::Defaults::embeddingProducerId,
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_READY)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::EmbeddingWeight),
        g_param_spec_float("embedding-weight",
                           "Embedding weight",
                           "Blend factor between IoU and embedding cost (0..1)"
                           "; Changeable while playing; applied to subsequent frames",
                           0.0f,
                           1.0f,
                           opk::tracker::Defaults::embeddingWeight,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::MinCosineSimilarity),
        g_param_spec_float("min-cosine-similarity",
                           "Min cosine similarity",
                           "Minimum cosine similarity to accept embedding contribution"
                           "; Changeable while playing; applied to subsequent frames",
                           -1.0f,
                           1.0f,
                           opk::tracker::Defaults::minCosineSimilarity,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::ReidReassociateThreshold),
        g_param_spec_float("reid-reassociate-threshold",
                           "ReID reassociate threshold",
                           "Similarity threshold to restore track from dormant gallery"
                           "; Changeable while playing; applied to subsequent frames",
                           -1.0f,
                           1.0f,
                           opk::tracker::Defaults::reidReassociateThreshold,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::DormantTrackHistorySeconds),
        g_param_spec_float("dormant-track-history-seconds",
                           "Dormant track history seconds",
                           "How long expired track embeddings remain available for reassociation"
                           "; Changeable while playing; applied to subsequent frames",
                           0.0f,
                           G_MAXFLOAT,
                           opk::tracker::Defaults::dormantTrackHistorySeconds,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::IouThreshold),
        g_param_spec_float("iou-threshold",
                           "IoU threshold",
                           "Minimum IoU for matching detection to track"
                           "; Changeable while playing; applied to subsequent frames",
                           0.0f,
                           1.0f,
                           opk::tracker::Defaults::iouThreshold,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::MaxMissedFrames),
        g_param_spec_int("max-missed-frames",
                         "Max missed frames",
                         "Frames to keep unmatched tracks alive"
                         "; Changeable while playing; applied to subsequent frames",
                         0,
                         G_MAXINT,
                         opk::tracker::Defaults::maxMissedFrames,
                         static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                  GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::MinHitsToConfirm),
        g_param_spec_int("min-hits-to-confirm",
                         "Min hits to confirm",
                         "Hits before track is shown"
                         "; Changeable while playing; applied to subsequent frames",
                         1,
                         G_MAXINT,
                         opk::tracker::Defaults::minHitsToConfirm,
                         static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                  GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::AppendTrackIdToText),
        g_param_spec_boolean("append-track-id-to-text",
                             "Append track ID",
                             "Append identity and association details to rendered track labels"
                             "; Changeable while playing; applied to subsequent frames",
                             opk::tracker::Defaults::appendIdentityIdToText,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::TraceHistorySeconds),
        g_param_spec_float("trace-history-seconds",
                           "Trace history seconds",
                           "Time-window for trace history, measured in elapsed tracker time "
                           "independently of forced Kalman fallback"
                           "; Changeable while playing; applied to subsequent frames",
                           0.0f,
                           G_MAXFLOAT,
                           opk::tracker::Defaults::traceHistorySeconds,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::KalmanDtFallback),
        g_param_spec_float("kalman-dt-fallback",
                           "Kalman dt fallback",
                           "Kalman time step used when timestamps are unavailable or forced"
                           "; Changeable while playing; applied to subsequent frames",
                           0.0001f,
                           G_MAXFLOAT,
                           opk::tracker::Defaults::kalmanDtFallback,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::KalmanDtForceFallback),
        g_param_spec_boolean("kalman-dt-force-fallback",
                             "Force Kalman dt fallback",
                             "Use kalman-dt-fallback instead of buffer timestamps"
                             "; Changeable while playing; applied to subsequent frames",
                             opk::tracker::Defaults::kalmanDtForceFallback,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::KalmanInitialCovariancePos),
        g_param_spec_float(
            "kalman-initial-covariance-pos",
            "Kalman initial covariance position",
            "Initial position covariance"
            "; Changeable while playing; applied to subsequent frames when creating new tracks; "
            "existing tracks retain their covariance",
            0.0f,
            G_MAXFLOAT,
            opk::tracker::Defaults::kalmanInitialCovariancePos,
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::KalmanInitialCovarianceVel),
        g_param_spec_float(
            "kalman-initial-covariance-vel",
            "Kalman initial covariance velocity",
            "Initial velocity covariance"
            "; Changeable while playing; applied to subsequent frames when creating new tracks; "
            "existing tracks retain their covariance",
            0.0f,
            G_MAXFLOAT,
            opk::tracker::Defaults::kalmanInitialCovarianceVel,
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::KalmanProcessNoisePos),
        g_param_spec_float("kalman-process-noise-pos",
                           "Kalman process noise position",
                           "Process noise on position"
                           "; Changeable while playing; applied to subsequent frames",
                           0.0f,
                           G_MAXFLOAT,
                           opk::tracker::Defaults::kalmanProcessNoisePos,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::KalmanProcessNoiseVel),
        g_param_spec_float("kalman-process-noise-vel",
                           "Kalman process noise velocity",
                           "Process noise on velocity"
                           "; Changeable while playing; applied to subsequent frames",
                           0.0f,
                           G_MAXFLOAT,
                           opk::tracker::Defaults::kalmanProcessNoiseVel,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::KalmanMeasurementNoisePos),
        g_param_spec_float("kalman-measurement-noise-pos",
                           "Kalman measurement noise position",
                           "Measurement noise on x/y"
                           "; Changeable while playing; applied to subsequent frames",
                           0.0f,
                           G_MAXFLOAT,
                           opk::tracker::Defaults::kalmanMeasurementNoisePos,
                           static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                    GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::UseKalman),
        g_param_spec_boolean("use-kalman",
                             "Use Kalman",
                             "Enable Kalman prediction and measurement smoothing"
                             "; Changeable while playing; applied to subsequent frames",
                             opk::tracker::Defaults::useKalman,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::EmitPredictedDetections),
        g_param_spec_boolean("emit-predicted-detections",
                             "Emit predicted detections",
                             "Append predicted-only tracks when detections are temporarily missing"
                             "; Changeable while playing; applied to subsequent frames",
                             opk::tracker::Defaults::emitPredictedDetections,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::EmitTrace),
        g_param_spec_boolean("emit-trace",
                             "Emit trace",
                             "Append trackTrace output for active tracks"
                             "; Changeable while playing; applied to subsequent frames",
                             opk::tracker::Defaults::emitTrace,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::AssociationMode),
        g_param_spec_string("association-mode",
                            "Association mode",
                            "Association strategy: hybrid, iou, or embedding"
                            "; Changeable while playing; applied to subsequent frames",
                            associationModeToString(opk::tracker::Defaults::associationMode),
                            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                     GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::InferId),
        g_param_spec_string(
            "infer-id",
            "ID of the inference element",
            "ID of the inference element (used in Plumber to identify the layers. "
            "Defaults to the name property of the element)"
            "; Set in NULL or READY; restart via READY resets tracking history for changed "
            "identity/content",
            "",
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_READY)));

    static GstStaticPadTemplate sinkPadTemplate = GST_STATIC_PAD_TEMPLATE(
        "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(gst::Tools::supportedVideoCaps));
    static GstStaticPadTemplate sourcePadTemplate = GST_STATIC_PAD_TEMPLATE(
        "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(gst::Tools::supportedVideoCaps));
    gst_element_class_add_static_pad_template(elementClass, &sinkPadTemplate);
    gst_element_class_add_static_pad_template(elementClass, &sourcePadTemplate);

    gst_element_class_set_static_metadata(
        elementClass,
        "OPK Tracker",
        "Filter/Effect/Video",
        "Tracks detections across frames using FrameResults metadata",
        "Arm Limited <perception-fdbck@arm.com>");

    baseTransformClass->start = gst_opktracker_start;
    baseTransformClass->stop = gst_opktracker_stop;
    baseTransformClass->set_caps = gst_opktracker_set_caps;
    baseTransformClass->sink_event = gst_opktracker_sink_event;
    baseTransformClass->transform_ip = gst_opktracker_transform_ip;
    baseTransformClass->prepare_output_buffer =
        [](GstBaseTransform *selfInParentType, GstBuffer *inputBuffer, GstBuffer **outputBuffer) {
            return gst::Tools::prepareVideoBuffer(selfInParentType, inputBuffer, outputBuffer);
        };
}

static void gst_opktracker_init(GstOpkTracker *self) {
    std::construct_at(&self->runtimeFilterUpdates);
    self->filterParams = g_strdup(defaultFilterParams);
    self->runtimeMembers = nullptr;

    self->inputProducers = g_strdup("[]");
    self->useEmbeddings = opk::tracker::Defaults::useEmbeddings;
    self->embeddingSpaceId = g_strdup(opk::tracker::Defaults::embeddingSpaceId);
    self->embeddingProducerId = g_strdup(opk::tracker::Defaults::embeddingProducerId);
    self->embeddingWeight = opk::tracker::Defaults::embeddingWeight;
    self->minCosineSimilarity = opk::tracker::Defaults::minCosineSimilarity;
    self->reidReassociateThreshold = opk::tracker::Defaults::reidReassociateThreshold;
    self->dormantTrackHistorySeconds = opk::tracker::Defaults::dormantTrackHistorySeconds;
    self->iouThreshold = opk::tracker::Defaults::iouThreshold;
    self->maxMissedFrames = opk::tracker::Defaults::maxMissedFrames;
    self->minHitsToConfirm = opk::tracker::Defaults::minHitsToConfirm;
    self->appendIdentityIdToText = opk::tracker::Defaults::appendIdentityIdToText;
    self->traceHistorySeconds = opk::tracker::Defaults::traceHistorySeconds;
    self->kalmanDtFallback = opk::tracker::Defaults::kalmanDtFallback;
    self->kalmanDtForceFallback = opk::tracker::Defaults::kalmanDtForceFallback;
    self->kalmanDtFallbackActive = FALSE;
    self->kalmanInitialCovariancePos = opk::tracker::Defaults::kalmanInitialCovariancePos;
    self->kalmanInitialCovarianceVel = opk::tracker::Defaults::kalmanInitialCovarianceVel;
    self->kalmanProcessNoisePos = opk::tracker::Defaults::kalmanProcessNoisePos;
    self->kalmanProcessNoiseVel = opk::tracker::Defaults::kalmanProcessNoiseVel;
    self->kalmanMeasurementNoisePos = opk::tracker::Defaults::kalmanMeasurementNoisePos;
    self->useKalman = opk::tracker::Defaults::useKalman;
    self->emitPredictedDetections = opk::tracker::Defaults::emitPredictedDetections;
    self->emitTrace = opk::tracker::Defaults::emitTrace;
    self->associationMode =
        g_strdup(associationModeToString(opk::tracker::Defaults::associationMode));
    self->inferId = nullptr;

    gst_video_info_init(&self->videoInfo);

    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_qos_enabled(GST_BASE_TRANSFORM(self), FALSE);
}

static gboolean opktracker_plugin_init(GstPlugin *plugin) {
    return gst_element_register(plugin, "opktracker", GST_RANK_NONE, GST_TYPE_OPKTRACKER);
}

GST_PLUGIN_DEFINE(GST_VERSION_MAJOR,
                  GST_VERSION_MINOR,
                  opktracker,
                  "OPK tracker based on FrameResults metadata",
                  opktracker_plugin_init,
                  "1.0",
                  "Apache 2.0",
                  PACKAGE,
                  "https://www.arm.com/")
