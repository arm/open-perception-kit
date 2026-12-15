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
#include "gst/gstelement.h"
#include "gst/gstpad.h"
#include <gst/audio/audio.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <fmt/core.h>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "glib-object.h"
#include "glib.h"

#include "AdaptiveInference.h"
#include "Log.h"
#include "LogReplay.h"
#include "opk/InferenceRegion.h"
#include "opk/InputBindings.h"
#include "opk/PcmRingBuffer.h"
#include "opk/Result.h"
#include "opk/Tools.h"

#include "op/OpChain.h"
#include "op/OpChainContext.h"

#include "gst/DetectionFilterControl.h"
#include "gst/FrameResultsMeta.h"
#include "gst/PromptInputsMeta.h"
#include "gst/PropertyGuard.h"
#include "gst/ResultInvalidationEvent.h"
#include "gst/ResultRequirementEvent.h"
#include "gst/Tools.h"
#include "mediaio/GstAudioFrame.h"
#include "mediaio/GstVideoFrame.h"

struct GstOpkInferMembers {
    std::string elementPath;
    std::shared_ptr<const opk::log::StageContext> logStage;
    static constexpr size_t audioBufferCapacity = size_t{16000} * 60;
    std::unique_ptr<opk::PcmRingBuffer> pcmAudioBuffer;
    size_t audioWindowSamples = 0;
    size_t audioHopSamples = 0;
    uint64_t nextAudioPosition = 0;
    bool audioDiscontinuity = true;
    uint64_t audioSourceFrames = 0;
    std::optional<uint64_t> audioOriginTimestampNs;
    std::string audioSessionId;
    uint64_t audioSegmentIndex = 0;

    void resetAudio() {
        if (pcmAudioBuffer)
            pcmAudioBuffer->clear();
        nextAudioPosition = 0;
        audioDiscontinuity = true;
        audioSourceFrames = 0;
        audioOriginTimestampNs.reset();
    }

    guint64 promptGeneration = 0;
    opk::op::OpChain opChain;
    opk::FiltersSnapshot runtimeFilterUpdates;
    std::map<std::string, std::vector<opk::OutputReference>> upstreamOutputs;
    std::optional<bool> inputIsLive;
    opk::InputBindingSnapshot appliedInputBindings;
    std::vector<opk::OutputReference> pendingInvalidation;
    opk::FilterSourceMap forwardedFilterSources;

    opk::Result<void> executeOpChain(opk::op::OpChainContext &opChainContext,
                                     GstPad *const inputPad) {
        if (!inputIsLive) {
            // Query on the first frame, after upstream has started. Unknown inputs must wait.
            GstQuery *const query = gst_query_new_latency();
            gboolean live = FALSE;
            if (gst_pad_peer_query(inputPad, query))
                gst_query_parse_latency(query, &live, nullptr, nullptr);
            inputIsLive = live;
            gst_query_unref(query);
        }
        return opChain.execute(opChainContext, !*inputIsLive);
    }

    opk::Result<void> setupOpChainFromJson(const std::string &filePath) {
        auto setupResult = opChain.setupFromFile(filePath);
        if (!setupResult) {
            return setupResult;
        }
        return {};
    }
};

// Property-owned state survives READY stop/start. Access only under the object lock.
struct GstOpkInferRegionControl {
    opk::InferenceRegion accepted;
    std::string startupError;
    uint32_t width = 0;
    uint32_t height = 0;
    bool audio = false;
    bool roiGeometryChanged = false;
    bool regionSnapshotChanged = false;
    bool sourceBasisChanged = false;
    std::vector<std::string> changedConsumers;
};

struct GstOpkInferRegionSnapshot {
    opk::PixelRect rect;
    bool explicitlyConfigured;
    bool active;
    opk::InputBindingSnapshot bindings;
    opk::FiltersSnapshot filters;
};

#ifndef PACKAGE
#define PACKAGE "opk-elements"
#endif

G_BEGIN_DECLS

#define GST_TYPE_OPKINFER (gst_opkinfer_get_type())
G_DECLARE_FINAL_TYPE(GstOpkInfer, gst_opkinfer, GST, OPKINFER, GstBaseTransform)

struct _GstOpkInfer {
    GstBaseTransform parent;

    // cached from caps
    GstVideoInfo videoInfo;
    GstAudioInfo audioInfo;
    gboolean isAudio;
    guint audioHopSamples;
    guint64 nextFrameId;
    gboolean frameIdsExhausted;

    // Properties
    gchar *opChainPath;
    guint64 promptGeneration;
    gboolean active;
    gboolean autoActivateModelDependencies;
    gboolean copyInput;
    gchar *inferId;

    gboolean qosEnabled;
    GstClockTime qosEarliestTime;
    guint64 processingSkipFrames;
    gdouble qosProportion;
    GstClockTime qosTimestamp;
    guint64 qosProcessed;
    guint64 qosDropped;
    guint64 qosGeneration;
    guint64 qosAcceptedEventsDebug;
    opk::AdaptiveInference adaptive;

    // a safe place for c++ stuff
    std::shared_ptr<GstOpkInferMembers> runtimeMembers;
    opk::InputBindingSnapshot inputBindings;
    GstOpkInferRegionControl region;
};

G_END_DECLS

G_DEFINE_TYPE(GstOpkInfer, gst_opkinfer, GST_TYPE_BASE_TRANSFORM)

// ---------------- GstBaseTransform virtuals ----------------
//
static const gchar *gst_opkinfer_get_effective_inferId(GstOpkInfer *self) {
    /* If user provided infer-id property, prefer it */
    if (self->inferId && self->inferId[0] != '\0')
        return self->inferId;

    /* Fallback to element name (always exists) */
    return GST_OBJECT_NAME(GST_ELEMENT(self));
}

static gboolean gst_opkinfer_is_active(GstOpkInfer *self) {
    GST_OBJECT_LOCK(self);
    const gboolean active = self->active;
    GST_OBJECT_UNLOCK(self);
    return active;
}

static std::shared_ptr<GstOpkInferMembers> gst_opkinfer_get_members(GstOpkInfer *const self) {
    g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
    return self->runtimeMembers;
}

static std::shared_ptr<GstOpkInferMembers> gst_opkinfer_prompt_runtime(GstOpkInfer *const self,
                                                                       const guint64 generation) {
    g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
    if (generation == self->promptGeneration && self->runtimeMembers &&
        generation == self->runtimeMembers->promptGeneration) {
        return self->runtimeMembers;
    }
    return nullptr;
}

static gchar *gst_opkinfer_validate_prompt(GstOpkInfer *const self,
                                           const opk::PromptSnapshot *const snapshot) {
    try {
        const auto members =
            snapshot ? gst_opkinfer_prompt_runtime(self, snapshot->destinationGeneration) : nullptr;
        if (!members) {
            return g_strdup("Prompt destination changed or is not ready");
        }
        const auto valid = members->opChain.validatePromptEdit(*snapshot);
        if (!valid) {
            return g_strdup(valid.error().info.c_str());
        }
        if (gst_opkinfer_prompt_runtime(self, snapshot->destinationGeneration) != members) {
            return g_strdup("Prompt destination changed during validation");
        }
        return nullptr;
    } catch (const std::exception &error) {
        return g_strdup(error.what());
    } catch (...) {
        return g_strdup("Prompt validation failed");
    }
}

static gchar *gst_opkinfer_prompt_capabilities(GstOpkInfer *const self,
                                               const gchar *const inferenceInstance,
                                               const gchar *const sourceName) {
    const auto members = gst_opkinfer_get_members(self);
    if (!members || !inferenceInstance || !sourceName) {
        return g_strdup("[]");
    }

    const auto capabilities = members->opChain.promptCapabilities(inferenceInstance, sourceName);
    auto entries = nlohmann::json::array();
    for (const auto &capability : capabilities) {
        const auto &format = capability.format;
        const auto &limits = capability.limits;
        entries.push_back({{"format", format.id},
                           {"major", format.major},
                           {"minor", format.minor},
                           {"maxGroups", limits.maxGroups},
                           {"maxReferences", limits.maxReferences},
                           {"maxReferenceDimension", limits.maxReferenceDimension},
                           {"maxReferenceBytes", limits.maxReferenceBytes},
                           {"maxDescriptionBytes", limits.maxDescriptionBytes},
                           {"maxTokens", capability.maxTokens}});
    }
    const auto serialized = entries.dump();
    return g_strdup(serialized.c_str());
}

static opk::InputBindingSnapshot gst_opkinfer_input_bindings(GstOpkInfer *const self) {
    g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
    return self->inputBindings;
}

// Concrete element identity, independent of infer-id aliases and auto-named pipelines.
static std::string gst_opkinfer_producer_id(GstOpkInfer *const self) {
    const auto members = gst_opkinfer_get_members(self);
    return members ? members->elementPath : gst::Tools::elementPath(GST_ELEMENT(self));
}

static opk::OutputReference gst_opkinfer_region_output(GstOpkInfer *const self) {
    return {opk::outputCapability<open_perception_kit::metadata::InferenceRegionT>().payloadType,
            gst_opkinfer_producer_id(self) + "/@region"};
}

static std::vector<opk::OutputReference> gst_opkinfer_outputs(GstOpkInfer *const self,
                                                              const GstOpkInferMembers &members) {
    auto outputs = members.opChain.getProvidedOutputs(gst_opkinfer_get_effective_inferId(self));
    GST_OBJECT_LOCK(self);
    const bool video = !self->region.audio;
    GST_OBJECT_UNLOCK(self);
    // Resolving the object path takes object locks itself.
    if (video)
        outputs.push_back(gst_opkinfer_region_output(self));
    return outputs;
}

static void gst_opkinfer_emit_result_requirements(GstOpkInfer *self) {
    if (!g_atomic_int_get(&self->autoActivateModelDependencies))
        return;
    const auto members = gst_opkinfer_get_members(self);
    if (members == nullptr)
        return;

    const auto bindings = gst_opkinfer_input_bindings(self);
    for (const auto &required : members->opChain.getRequiredInputs(
             gst_opkinfer_get_effective_inferId(self), opk::inputBindingValues(bindings))) {
        if (required.producerId.empty())
            continue;
        GstStructure *structure = opk::result_requirement_event::structure(
            opk::result_requirement_event::k_name, {required.payloadType, required.producerId});
        gst_pad_push_event(GST_BASE_TRANSFORM_SINK_PAD(self),
                           gst_event_new_custom(GST_EVENT_CUSTOM_UPSTREAM, structure));
    }
}

static bool gst_opkinfer_provides_result(GstOpkInfer *self, const opk::OutputReference &required) {
    const auto members = gst_opkinfer_get_members(self);
    if (members == nullptr)
        return false;
    const auto outputs = gst_opkinfer_outputs(self, *members);
    return std::ranges::any_of(outputs,
                               [&](const auto &output) { return opk::provides(output, required); });
}

static void gst_opkinfer_activate_for_result_requirement(GstOpkInfer *self) {
    if (gst_opkinfer_is_active(self))
        gst_opkinfer_emit_result_requirements(self);
    else
        g_object_set(self, "active", TRUE, nullptr);
}

static void gst_opkinfer_push_model_registration(GstOpkInfer *self) {
    const auto members = gst_opkinfer_get_members(self);
    if (members == nullptr)
        return;

    GstPad *sourcePad = gst_element_get_static_pad(GST_ELEMENT(self), "src");
    if (sourcePad == nullptr)
        return;

    GstStructure *structure = gst_structure_new("opk-model-register",
                                                "model-name",
                                                G_TYPE_STRING,
                                                members->opChain.getName().c_str(),
                                                "element-name",
                                                G_TYPE_STRING,
                                                GST_OBJECT_NAME(self),
                                                "element-path",
                                                G_TYPE_STRING,
                                                gst_opkinfer_producer_id(self).c_str(),
                                                "active",
                                                G_TYPE_BOOLEAN,
                                                gst_opkinfer_is_active(self),
                                                nullptr);
    if (!members->opChain.getDisplayName().empty()) {
        gst_structure_set(structure,
                          "display-name",
                          G_TYPE_STRING,
                          members->opChain.getDisplayName().c_str(),
                          nullptr);
    }
    if (!members->opChain.getTask().empty()) {
        gst_structure_set(
            structure, "task", G_TYPE_STRING, members->opChain.getTask().c_str(), nullptr);
    }
    if (!members->opChain.getRuntime().empty()) {
        gst_structure_set(
            structure, "runtime", G_TYPE_STRING, members->opChain.getRuntime().c_str(), nullptr);
    }
    opk::result_requirement_event::writeList(
        structure, "provided-outputs", gst_opkinfer_outputs(self, *members));
    opk::result_requirement_event::writeList(
        structure,
        "required-inputs",
        members->opChain.getRequiredInputs(
            gst_opkinfer_get_effective_inferId(self),
            opk::inputBindingValues(gst_opkinfer_input_bindings(self))));
    std::vector<opk::OutputReference> available;
    GST_OBJECT_LOCK(self);
    for (const auto &[element, outputs] : members->upstreamOutputs)
        available.insert(available.end(), outputs.begin(), outputs.end());
    GST_OBJECT_UNLOCK(self);
    opk::result_requirement_event::writeList(structure, "available-inputs", available);
    // Control updates must not wait for a stream lock held by paused video preroll.
    gst_pad_push_event(sourcePad, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB, structure));
    gst_object_unref(sourcePad);
}

static void gst_opkinfer_reset_legacy_qos_unlocked(GstOpkInfer *self) {
    self->qosEarliestTime = GST_CLOCK_TIME_NONE;
    self->processingSkipFrames = 0;
    self->qosProportion = 1.0;
    self->qosTimestamp = GST_CLOCK_TIME_NONE;
    self->qosProcessed = 0;
    self->qosDropped = 0;
    ++self->qosGeneration;
}

static void gst_opkinfer_notify_stride_change(GstOpkInfer *self, const bool strideChanged) {
    if (strideChanged)
        g_object_notify(G_OBJECT(self), "current-inference-n");
}

static guint gst_opkinfer_current_stride_unlocked(const GstOpkInfer *self) {
    return g_atomic_int_get(&self->isAudio) ? 1u : self->adaptive.currentN();
}

static bool gst_opkinfer_reset_qos_unlocked(GstOpkInfer *self) {
    const guint previousN = gst_opkinfer_current_stride_unlocked(self);
    gst_opkinfer_reset_legacy_qos_unlocked(self);
    self->adaptive.reset(gst_util_get_timestamp());
    return gst_opkinfer_current_stride_unlocked(self) != previousN;
}

static void gst_opkinfer_reset_qos(GstOpkInfer *self) {
    GST_OBJECT_LOCK(self);
    const bool strideChanged = gst_opkinfer_reset_qos_unlocked(self);
    GST_OBJECT_UNLOCK(self);
    gst_opkinfer_notify_stride_change(self, strideChanged);
}

static void gst_opkinfer_reset_cadence(GstOpkInfer *self) {
    GST_OBJECT_LOCK(self);
    const bool strideChanged = self->adaptive.enabled && gst_opkinfer_reset_qos_unlocked(self);
    GST_OBJECT_UNLOCK(self);
    gst_opkinfer_notify_stride_change(self, strideChanged);
}

static bool gst_opkinfer_is_yuv_format(GstVideoFormat format) {
    return format == GST_VIDEO_FORMAT_I420 || format == GST_VIDEO_FORMAT_NV12 ||
           format == GST_VIDEO_FORMAT_YUY2;
}

static bool gst_opkinfer_has_supported_or_defaultable_yuv_colorimetry(const GstVideoInfo &info) {
    const GstVideoColorimetry colorimetry = GST_VIDEO_INFO_COLORIMETRY(&info);

    switch (colorimetry.matrix) {
    case GST_VIDEO_COLOR_MATRIX_UNKNOWN:
    case GST_VIDEO_COLOR_MATRIX_BT601:
    case GST_VIDEO_COLOR_MATRIX_BT709:
    case GST_VIDEO_COLOR_MATRIX_BT2020:
        break;
    default:
        return false;
    }

    switch (colorimetry.range) {
    case GST_VIDEO_COLOR_RANGE_UNKNOWN:
    case GST_VIDEO_COLOR_RANGE_0_255:
    case GST_VIDEO_COLOR_RANGE_16_235:
        return true;
    default:
        return false;
    }
}

static gboolean gst_opkinfer_start(GstBaseTransform *selfInParentType) {
    auto *self = reinterpret_cast<GstOpkInfer *>(selfInParentType);

    self->nextFrameId = 0;
    self->frameIdsExhausted = FALSE;
    gst_opkinfer_reset_qos(self);

    GST_OBJECT_LOCK(self);
    const auto roiError = self->region.startupError;
    self->region.width = self->region.height = 0;
    self->region.audio = false;
    self->region.roiGeometryChanged = false;
    self->region.sourceBasisChanged = false;
    self->region.changedConsumers.clear();
    GST_OBJECT_UNLOCK(self);
    if (!roiError.empty()) {
        GST_ELEMENT_ERROR(
            self, RESOURCE, SETTINGS, ("Invalid startup ROI: %s", roiError.c_str()), (nullptr));
        return FALSE;
    }

    auto members = std::make_unique<GstOpkInferMembers>();
    members->elementPath = gst::Tools::elementPath(GST_ELEMENT(self));
    members->logStage = std::make_shared<const opk::log::StageContext>(
        gst::Tools::logPipelineId(GST_ELEMENT(self)), gst_opkinfer_get_effective_inferId(self));
    const opk::log::ScopedStageLog stageLog(members->logStage);

    g_autofree gchar *path = nullptr;
    {
        g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
        path = g_strdup(self->opChainPath);
        members->promptGeneration = self->promptGeneration;
    }
    if (!path || !path[0]) {
        opk::log::error("opchain-path is mandatory but not set\n");
        GST_ELEMENT_ERROR(
            self, RESOURCE, SETTINGS, ("opchain-path is mandatory but not set"), (nullptr));
        return FALSE;
    }

    if (auto setupResult = members->setupOpChainFromJson(path); !setupResult) {
        opk::log::error(
            "Error while setting up op-chain [{}]: {}\n", path, setupResult.error().toString());

        GST_ELEMENT_ERROR(self,
                          RESOURCE,
                          FAILED,
                          ("Failed to setup op-chain: %s", setupResult.error().info.c_str()),
                          ("%s", path));

        return FALSE;
    }

    GST_OBJECT_LOCK(self);
    if (members->promptGeneration != self->promptGeneration) {
        GST_OBJECT_UNLOCK(self);
        GST_ELEMENT_ERROR(
            self, RESOURCE, SETTINGS, ("opchain-path changed during setup"), (nullptr));
        return FALSE;
    }
    if (!self->region.startupError.empty()) {
        const auto error = self->region.startupError;
        GST_OBJECT_UNLOCK(self);
        GST_ELEMENT_ERROR(
            self, RESOURCE, SETTINGS, ("Invalid startup ROI: %s", error.c_str()), (nullptr));
        return FALSE;
    }
    if (const auto valid = members->opChain.validateInferenceRegion(self->region.accepted);
        !valid) {
        GST_OBJECT_UNLOCK(self);
        GST_ELEMENT_ERROR(self, RESOURCE, SETTINGS, ("%s", valid.error().info.c_str()), (nullptr));
        return FALSE;
    }
    if (const auto valid =
            members->opChain.validateInputBindings(opk::inputBindingValues(self->inputBindings));
        !valid) {
        GST_OBJECT_UNLOCK(self);
        opk::log::error("Invalid input connections: {}\n", valid.error().info);
        GST_ELEMENT_ERROR(self,
                          RESOURCE,
                          SETTINGS,
                          ("Invalid input connections: %s", valid.error().info.c_str()),
                          (nullptr));
        return FALSE;
    }
    members->appliedInputBindings = self->inputBindings;
    self->runtimeMembers = std::move(members);
    // A reloaded descriptor can reuse member IDs from the previous installation.
    g_object_set_data(G_OBJECT(self), opk::detectionFilterTargetIdKey, nullptr);
    GST_OBJECT_UNLOCK(self);

    g_object_notify(G_OBJECT(self), opk::membersSupportingDetectionFilterProperty);
    gst_opkinfer_push_model_registration(self);

    return TRUE;
}

static gboolean gst_opkinfer_stop(GstBaseTransform *selfInParentType) {
    auto *self = reinterpret_cast<GstOpkInfer *>(selfInParentType);
    gst_opkinfer_reset_qos(self);
    std::shared_ptr<GstOpkInferMembers> retiredMembers;
    GST_OBJECT_LOCK(self);
    retiredMembers.swap(self->runtimeMembers);
    self->region.width = self->region.height = 0;
    self->region.audio = false;
    GST_OBJECT_UNLOCK(self);
    g_object_notify(G_OBJECT(self), opk::membersSupportingDetectionFilterProperty);
    return TRUE;
}

static GstStateChangeReturn gst_opkinfer_change_state(GstElement *selfInParentType,
                                                      GstStateChange transition) {
    if (transition == GST_STATE_CHANGE_PLAYING_TO_PAUSED ||
        transition == GST_STATE_CHANGE_PAUSED_TO_PLAYING)
        gst_opkinfer_reset_cadence(GST_OPKINFER(selfInParentType));

    const auto result =
        GST_ELEMENT_CLASS(gst_opkinfer_parent_class)->change_state(selfInParentType, transition);
    if (result != GST_STATE_CHANGE_FAILURE && transition == GST_STATE_CHANGE_PAUSED_TO_PLAYING &&
        gst_opkinfer_is_active(GST_OPKINFER(selfInParentType))) {
        gst_opkinfer_emit_result_requirements(GST_OPKINFER(selfInParentType));
    }
    return result;
}

static GstCaps *gst_opkinfer_transform_caps(GstBaseTransform *selfInParentType,
                                            GstPadDirection direction,
                                            GstCaps *caps,
                                            GstCaps *filter) {
    const bool copyVideo = g_atomic_int_get(&GST_OPKINFER(selfInParentType)->copyInput);
    GstCaps *result = gst_caps_is_any(caps) ? gst_caps_copy(caps) : gst_caps_new_empty();
    for (guint capsIndex = 0; capsIndex < gst_caps_get_size(caps); ++capsIndex) {
        GstCaps *const entry = gst_caps_copy_nth(caps, capsIndex);
        if (gst_structure_has_name(gst_caps_get_structure(entry, 0), "video/x-raw")) {
            gst_caps_append(result,
                            gst::Tools::transformVideoCaps(direction, entry, nullptr, copyVideo));
            gst_caps_unref(entry);
        } else {
            // copy-input changes video memory negotiation only. Audio retains its caps.
            gst_caps_append(result, entry);
        }
    }
    if (filter != nullptr) {
        GstCaps *const intersection =
            gst_caps_intersect_full(filter, result, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(result);
        result = intersection;
    }
    return result;
}

static void gst_opkinfer_set_audio_mode(GstOpkInfer *self, const bool isAudio) {
    GST_OBJECT_LOCK(self);
    const guint previousN = gst_opkinfer_current_stride_unlocked(self);
    g_atomic_int_set(&self->isAudio, isAudio);
    if (self->adaptive.enabled)
        gst_opkinfer_reset_qos_unlocked(self);
    const bool strideChanged = gst_opkinfer_current_stride_unlocked(self) != previousN;
    GST_OBJECT_UNLOCK(self);
    gst_opkinfer_notify_stride_change(self, strideChanged);
}

static gboolean
gst_opkinfer_set_caps(GstBaseTransform *selfInParentType, GstCaps *inCaps, GstCaps *outCaps) {
    auto *self = reinterpret_cast<GstOpkInfer *>(selfInParentType);
    (void)outCaps;

    if (gst_structure_has_name(gst_caps_get_structure(inCaps, 0), "audio/x-raw")) {
        GST_OBJECT_LOCK(self);
        const bool hasRegion = self->region.accepted.explicitlyConfigured;
        GST_OBJECT_UNLOCK(self);
        if (hasRegion) {
            GST_ELEMENT_ERROR(
                self, RESOURCE, SETTINGS, ("roi is not supported for audio"), (nullptr));
            return FALSE;
        }
        GstAudioInfo audioInfo;
        if (!gst_audio_info_from_caps(&audioInfo, inCaps) ||
            !opk::mediaio::gst::GstAudioFrame::supports(audioInfo)) {
            GST_ERROR_OBJECT(self, "Unsupported raw audio caps");
            return FALSE;
        }
        if (!self->runtimeMembers)
            return FALSE;
        const auto required = self->runtimeMembers->opChain.getRequiredAudioSamples();
        if (!required) {
            GST_ERROR_OBJECT(self, "%s", required.error().toString().c_str());
            return FALSE;
        }
        const size_t window = *required;
        const size_t hopSamples = self->audioHopSamples ? self->audioHopSamples : window;
        if (!window || window > GstOpkInferMembers::audioBufferCapacity || hopSamples > window) {
            GST_ERROR_OBJECT(self,
                             "Audio requires a PCM window within ring capacity and hop <= window");
            return FALSE;
        }
        GST_OBJECT_LOCK(self);
        if (self->region.accepted.explicitlyConfigured) {
            GST_OBJECT_UNLOCK(self);
            GST_ELEMENT_ERROR(
                self, RESOURCE, SETTINGS, ("roi is not supported for audio"), (nullptr));
            return FALSE;
        }
        self->runtimeMembers->resetAudio();
        self->audioInfo = audioInfo;
        self->region.audio = true;
        self->region.width = self->region.height = 0;
        self->runtimeMembers->audioWindowSamples = window;
        self->runtimeMembers->audioHopSamples = hopSamples;
        GST_OBJECT_UNLOCK(self);
        gst_opkinfer_set_audio_mode(self, true);
        gst_opkinfer_push_model_registration(self);
        return TRUE;
    }

    GstVideoInfo videoInfo;
    gst_video_info_init(&videoInfo);
    if (!gst_video_info_from_caps(&videoInfo, inCaps)) {
        GST_ERROR_OBJECT(self, "Failed to parse input caps");
        return FALSE;
    }

    const auto format = GST_VIDEO_INFO_FORMAT(&videoInfo);
    if (format != GST_VIDEO_FORMAT_BGRA && format != GST_VIDEO_FORMAT_RGB &&
        format != GST_VIDEO_FORMAT_I420 && format != GST_VIDEO_FORMAT_NV12 &&
        format != GST_VIDEO_FORMAT_YUY2) {
        GST_ERROR_OBJECT(self, "Unsupported format (expected BGRA, RGB, I420, NV12, or YUY2)");
        return FALSE;
    }

    if (gst_opkinfer_is_yuv_format(format) &&
        !gst_opkinfer_has_supported_or_defaultable_yuv_colorimetry(videoInfo)) {
        const GstVideoColorimetry colorimetry = GST_VIDEO_INFO_COLORIMETRY(&videoInfo);
        GST_ERROR_OBJECT(self,
                         "Unsupported YUV colorimetry/range (matrix=%d, range=%d)",
                         static_cast<int>(colorimetry.matrix),
                         static_cast<int>(colorimetry.range));
        return FALSE;
    }

    GST_OBJECT_LOCK(self);
    auto &region = self->region;
    const auto width = GST_VIDEO_INFO_WIDTH(&videoInfo);
    const auto height = GST_VIDEO_INFO_HEIGHT(&videoInfo);
    auto resolved = region.accepted.resolve(width, height);
    if (resolved && self->runtimeMembers) {
        const auto valid =
            self->runtimeMembers->opChain.validateInferenceRegion(region.accepted, width, height);
        if (!valid)
            resolved = tl::unexpected(valid.error());
    }
    if (resolved) {
        // Compare the accepted interpretation, not just its dimensions: PAR,
        // colorimetry, chroma site and timing can also change model inputs/basis.
        region.sourceBasisChanged |= region.audio || !region.width ||
                                     !gst::Tools::videoInfoIsEqual(self->videoInfo, videoInfo);
        self->videoInfo = videoInfo;
        region.width = width;
        region.height = height;
        region.audio = false;
        if (self->runtimeMembers)
            self->runtimeMembers->resetAudio();
    }
    GST_OBJECT_UNLOCK(self);
    if (!resolved) {
        GST_ELEMENT_ERROR(
            self, RESOURCE, SETTINGS, ("%s", resolved.error().info.c_str()), (nullptr));
        return FALSE;
    }

    gst_opkinfer_set_audio_mode(self, false);
    gst_opkinfer_push_model_registration(self);
    return TRUE;
}

static GstClockTime gst_opkinfer_saturating_add(GstClockTime timestamp, GstClockTime duration) {
    return duration >= GST_CLOCK_TIME_NONE - timestamp ? GST_CLOCK_TIME_NONE - 1
                                                       : timestamp + duration;
}

static const char *
gst_opkinfer_adjustment_reason(const opk::AdaptiveInference::Adjustment adjustment) {
    using Adjustment = opk::AdaptiveInference::Adjustment;
    switch (adjustment) {
    case Adjustment::SustainedPressure:
        return "two low FPS windows with sustained inference load";
    case Adjustment::TrialStarted:
        return "starting recovery trial after three qualifying windows";
    case Adjustment::TrialBelowTarget:
        return "rolling back recovery trial after two windows below target FPS";
    case Adjustment::TrialInconclusive:
        return "rolling back recovery trial after six inconclusive windows";
    }
    return "";
}

static gboolean gst_opkinfer_src_event(GstBaseTransform *selfInParentType, GstEvent *event) {
    auto *self = GST_OPKINFER(selfInParentType);
    const auto eventType = GST_EVENT_TYPE(event);

    if (eventType == GST_EVENT_CUSTOM_UPSTREAM) {
        const GstStructure *structure = gst_event_get_structure(event);
        if (structure != nullptr &&
            gst_structure_has_name(structure, opk::result_requirement_event::k_name)) {
            const auto required = opk::result_requirement_event::read(structure);
            if (required && *required != gst_opkinfer_region_output(self) &&
                gst_opkinfer_provides_result(self, *required))
                gst_opkinfer_activate_for_result_requirement(self);
        }

        if (structure && gst_structure_has_name(structure, opk::video_input_fps::eventName)) {
            GST_OBJECT_LOCK(self);
            const bool consume =
                self->active && self->adaptive.enabled && !g_atomic_int_get(&self->isAudio);
            const auto sample = consume && self->adaptive.automatic()
                                    ? opk::video_input_fps::readSample(structure)
                                    : std::nullopt;
            const guint previousN = gst_opkinfer_current_stride_unlocked(self);
            const auto adjustment = consume && sample
                                        ? self->adaptive.observe(*sample, gst_util_get_timestamp())
                                        : std::nullopt;
            const guint currentN = gst_opkinfer_current_stride_unlocked(self);
            const bool frozen = self->adaptive.frozen();
            if (adjustment)
                ++self->qosGeneration;
            GST_OBJECT_UNLOCK(self);
            if (adjustment) {
                opk::log::info("{}: adaptive inference N {} -> {} at {:.2f} sink-input FPS ({}{})",
                               GST_ELEMENT_NAME(self),
                               previousN,
                               currentN,
                               sample->fps(),
                               gst_opkinfer_adjustment_reason(*adjustment),
                               frozen ? ". Automatic cadence frozen after two failed trials" : "");
                gst_opkinfer_notify_stride_change(self, previousN != currentN);
            }
            if (consume) {
                gst_event_unref(event);
                return TRUE;
            }
        }
    }

    if (eventType == GST_EVENT_QOS) {
        GST_OBJECT_LOCK(self);
        const bool handleQos =
            self->active &&
            (self->qosEnabled || (self->adaptive.enabled && !g_atomic_int_get(&self->isAudio)));
        const guint64 qosGeneration = self->qosGeneration;
        GST_OBJECT_UNLOCK(self);

        if (!handleQos)
            return GST_BASE_TRANSFORM_CLASS(gst_opkinfer_parent_class)
                ->src_event(selfInParentType, event);

        GstQOSType qosType = GST_QOS_TYPE_UNDERFLOW;
        gdouble proportion = 1.0;
        GstClockTimeDiff qosJitter = 0;
        GstClockTime timestamp = GST_CLOCK_TIME_NONE;
        gst_event_parse_qos(event, &qosType, &proportion, &qosJitter, &timestamp);

        GstClockTime qosEarliestTime = GST_CLOCK_TIME_NONE;
        if (qosType == GST_QOS_TYPE_UNDERFLOW && qosJitter > 0 &&
            GST_CLOCK_TIME_IS_VALID(timestamp)) {
            const auto lateness = static_cast<GstClockTime>(qosJitter);
            qosEarliestTime = gst_opkinfer_saturating_add(timestamp, lateness);
        }

        GST_OBJECT_LOCK(self);
        const bool controlsCadence = self->adaptive.enabled && !g_atomic_int_get(&self->isAudio);
        const bool publishQos = self->active && (self->qosEnabled || controlsCadence) &&
                                qosGeneration == self->qosGeneration;
        if (publishQos) {
            if (!controlsCadence)
                self->qosEarliestTime = qosEarliestTime;
            self->qosProportion = proportion;
            self->qosTimestamp = timestamp;
            ++self->qosAcceptedEventsDebug;
        }
        GST_OBJECT_UNLOCK(self);

        if (!publishQos)
            return GST_BASE_TRANSFORM_CLASS(gst_opkinfer_parent_class)
                ->src_event(selfInParentType, event);

        g_object_notify(G_OBJECT(self), "qos-accepted-events-debug");

        GST_DEBUG_OBJECT(self,
                         "Received QoS event: type=%d proportion=%f diff=%" G_GINT64_FORMAT
                         " timestamp=%" G_GUINT64_FORMAT,
                         qosType,
                         proportion,
                         qosJitter,
                         timestamp);

        // This element owns the QoS policy for inference. Consuming the event
        // prevents upstream decoders from dropping the video buffer itself.
        gst_event_unref(event);
        return TRUE;
    }

    // Unrelated events keep the native path.
    return GST_BASE_TRANSFORM_CLASS(gst_opkinfer_parent_class)->src_event(selfInParentType, event);
}

static gboolean gst_opkinfer_sink_event(GstBaseTransform *selfInParentType, GstEvent *event) {
    auto *const self = GST_OPKINFER(selfInParentType);
    const auto eventType = GST_EVENT_TYPE(event);
    auto *const infer = GST_OPKINFER(selfInParentType);
    if (opk::result_invalidation_event::matches(event)) {
        const auto members = gst_opkinfer_get_members(infer);
        auto affected =
            opk::result_requirement_event::readOutputs(gst_event_get_structure(event), "outputs");
        opk::FilterSourceMap declarations;
        try {
            declarations =
                opk::result_invalidation_event::readFilterSources(gst_event_get_structure(event));
        } catch (const std::exception &error) {
            gst_event_unref(event);
            GST_ELEMENT_ERROR(infer, STREAM, FAILED, ("%s", error.what()), (nullptr));
            return FALSE;
        }
        gst_event_unref(event);
        if (affected.empty()) {
            GST_ELEMENT_ERROR(
                infer, STREAM, FAILED, ("Invalid result invalidation event"), (nullptr));
            return FALSE;
        }
        if (members) {
            try {
                for (const auto &output : affected) {
                    if (output.payloadType !=
                        opk::outputCapability<open_perception_kit::metadata::FilteredDetectionsT>()
                            .payloadType)
                        continue;
                    members->forwardedFilterSources.erase(output.producerId);
                    if (declarations.contains(output.producerId))
                        members->forwardedFilterSources.emplace(output.producerId,
                                                                declarations.at(output.producerId));
                }
                affected = members->opChain.invalidateImageState(
                    std::move(affected),
                    gst_opkinfer_get_effective_inferId(infer),
                    opk::inputBindingValues(members->appliedInputBindings),
                    opk::op::ImageInvalidationScope::DependenciesOnly,
                    {},
                    declarations);
            } catch (const std::exception &error) {
                GST_ELEMENT_ERROR(infer, STREAM, FAILED, ("%s", error.what()), (nullptr));
                return FALSE;
            }
            for (const auto &output : affected)
                opk::result_invalidation_event::append(members->pendingInvalidation, output);
            // Bindings and active filter policy are snapshotted with the next buffer.
            // Publish the complete expansion there, before any following buffer.
            return TRUE;
        }
        return opk::result_invalidation_event::publish(
            GST_BASE_TRANSFORM_SRC_PAD(infer), affected, declarations);
    }
    if (eventType == GST_EVENT_CUSTOM_DOWNSTREAM_OOB) {
        const auto *const structure = gst_event_get_structure(event);
        if (structure && gst_structure_has_name(structure, "opk-model-register")) {
            const auto *element = gst_structure_get_string(structure, "element-path");
            if (!element)
                element = gst_structure_get_string(structure, "element-name");
            const auto members = gst_opkinfer_get_members(self);
            if (element && members) {
                const auto outputs =
                    opk::result_requirement_event::readOutputs(structure, "provided-outputs");
                const auto own = gst_opkinfer_outputs(self, *members);
                if (std::ranges::any_of(outputs, [&](const auto &upstream) {
                        return std::ranges::any_of(own, [&](const auto &output) {
                            return upstream.producerId == output.producerId;
                        });
                    })) {
                    GST_ELEMENT_ERROR(self,
                                      RESOURCE,
                                      SETTINGS,
                                      ("Producer instance IDs must be unique along the pipeline"),
                                      (nullptr));
                    gst_event_unref(event);
                    return FALSE;
                }
                GST_OBJECT_LOCK(self);
                const bool changed = members->upstreamOutputs[element] != outputs;
                members->upstreamOutputs[element] = outputs;
                GST_OBJECT_UNLOCK(self);
                if (changed)
                    gst_opkinfer_push_model_registration(self);
            }
        }
    }
    switch (eventType) {
    case GST_EVENT_STREAM_START:
        gst_opkinfer_reset_cadence(self);
        GST_OBJECT_LOCK(infer);
        infer->region.sourceBasisChanged = true;
        GST_OBJECT_UNLOCK(infer);
        if (const auto members = gst_opkinfer_get_members(GST_OPKINFER(selfInParentType))) {
            members->resetAudio();
            members->inputIsLive.reset();
        }
        if (gst_opkinfer_is_active(self))
            gst_opkinfer_emit_result_requirements(self);
        break;
    case GST_EVENT_SEGMENT:
    case GST_EVENT_GAP:
    case GST_EVENT_FLUSH_START:
    case GST_EVENT_FLUSH_STOP:
        // FLUSH_START can arrive concurrently with processing. Reset audio only on
        // serialized stream events or FLUSH_STOP, once processing has stopped.
        if (eventType != GST_EVENT_FLUSH_START) {
            if (const auto members = gst_opkinfer_get_members(self))
                members->resetAudio();
            if (eventType == GST_EVENT_FLUSH_STOP) {
                GST_OBJECT_LOCK(infer);
                infer->region.sourceBasisChanged = true;
                GST_OBJECT_UNLOCK(infer);
            }
        }
        if (eventType == GST_EVENT_GAP) {
            GST_OBJECT_LOCK(self);
            gst_opkinfer_reset_legacy_qos_unlocked(self);
            GST_OBJECT_UNLOCK(self);
        } else {
            gst_opkinfer_reset_qos(self);
        }
        break;
    default:
        break;
    }
    return GST_BASE_TRANSFORM_CLASS(gst_opkinfer_parent_class)->sink_event(selfInParentType, event);
}

struct GstOpkInferFramePolicy {
    bool active;
    GstClockTime frameStartedAt;
    bool legacyQos;
    bool skipInference;
    gdouble qosProportion;
    GstClockTimeDiff qosJitter;
    GstClockTime qosTimestamp;
    guint64 qosGeneration;
};

static GstOpkInferFramePolicy gst_opkinfer_get_frame_policy_unlocked(GstOpkInfer *self,
                                                                     GstClockTime runningTime) {
    const bool controlsCadence = self->adaptive.enabled;
    const bool legacyQos = self->active && self->qosEnabled && !controlsCadence;
    const bool qosSkip = legacyQos && GST_CLOCK_TIME_IS_VALID(runningTime) &&
                         GST_CLOCK_TIME_IS_VALID(self->qosEarliestTime) &&
                         runningTime <= self->qosEarliestTime;
    const bool processingSkip = legacyQos && self->processingSkipFrames > 0;
    if (processingSkip)
        --self->processingSkipFrames;
    if (GST_CLOCK_TIME_IS_VALID(runningTime) && GST_CLOCK_TIME_IS_VALID(self->qosEarliestTime) &&
        runningTime > self->qosEarliestTime) {
        self->qosEarliestTime = GST_CLOCK_TIME_NONE;
    }
    const bool cadenceSkip = self->active && controlsCadence && self->adaptive.skipFrame();
    const GstOpkInferFramePolicy policy{
        self->active != FALSE,
        self->active && self->adaptive.automatic() ? gst_util_get_timestamp() : GST_CLOCK_TIME_NONE,
        legacyQos,
        qosSkip || processingSkip || cadenceSkip,
        qosSkip ? self->qosProportion : 1.0,
        qosSkip ? GST_CLOCK_DIFF(runningTime, self->qosEarliestTime) : 0,
        self->qosTimestamp,
        self->qosGeneration};
    return policy;
}

static std::shared_ptr<opk::mediaio::VideoFrame>
gst_opkinfer_retain_video_frame(GstOpkInfer *self, GstBuffer *buffer) {
    const bool dmaBuf = opk::mediaio::gst::GstVideoFrame::hasDmaBufContent(buffer);
    if (dmaBuf || opk::mediaio::gst::GstVideoFrame::hasDirectCpuAddress(buffer)) {
        auto frame{dmaBuf ? opk::mediaio::gst::GstVideoFrame::retainDmaBuf(buffer, self->videoInfo)
                          : opk::mediaio::gst::GstVideoFrame::mapGstBuffer(
                                buffer, self->videoInfo, opk::AccessMode::Read)};
        if (!frame) {
            GST_ELEMENT_ERROR(self,
                              RESOURCE,
                              FAILED,
                              ("Failed to retain video buffer for preprocessing."),
                              ("%s: %s",
                               self->opChainPath,
                               dmaBuf ? "DMA-BUF input has invalid video information."
                                      : "System-memory video mapping failed."));
        }
        return frame;
    }

    GST_ELEMENT_ERROR(
        self, RESOURCE, FAILED, ("Unsupported GstBuffer memory type."), ("%s", self->opChainPath));
    return nullptr;
}

static GstFlowReturn gst_opkinfer_prepare_output_buffer(GstBaseTransform *const selfInParentType,
                                                        GstBuffer *const inputBuffer,
                                                        GstBuffer **const outputBuffer) {
    auto *const self = GST_OPKINFER(selfInParentType);
    if (g_atomic_int_get(&self->isAudio))
        return GST_BASE_TRANSFORM_CLASS(gst_opkinfer_parent_class)
            ->prepare_output_buffer(selfInParentType, inputBuffer, outputBuffer);
    return gst::Tools::prepareVideoBuffer(
        selfInParentType, inputBuffer, outputBuffer, g_atomic_int_get(&self->copyInput));
}

/// Execute one scheduled PCM window against writable result metadata.
static GstFlowReturn
gst_opkinfer_process_audio_window(GstOpkInfer *self,
                                  const opk::PcmRingBuffer::View &window,
                                  const opk::InputBindingSnapshot &bindings,
                                  open_perception_kit::FrameResults &frameResults,
                                  std::string &opChainError) {
    auto &members = *self->runtimeMembers;
    opk::op::OpChainContext context;
    context.frameResults = &frameResults;
    context.inputBindings = bindings;
    context.inferenceInfo.inferElementId = gst_opkinfer_get_effective_inferId(self);
    context.pcmViews.emplace("pipelineAudioData", window);
    auto &audio = context.inferenceInfo.audio;
    if (members.audioSessionId.empty()) {
        gchar *const token = g_uuid_string_random();
        members.audioSessionId = token;
        g_free(token);
    }
    if (members.audioDiscontinuity) {
        if (members.audioSegmentIndex == G_MAXUINT64) {
            opChainError = "Audio continuity segment counter exhausted";
            return GST_FLOW_ERROR;
        }
        ++members.audioSegmentIndex;
    }
    audio.sourceId =
        opk::producerInstanceId(context.inferenceInfo.inferElementId, "pipelineAudioData");
    audio.sessionId = members.audioSessionId;
    audio.segmentIndex = members.audioSegmentIndex;
    audio.sampleRateHz = opk::PcmRingBuffer::frequency;
    audio.discontinuity = members.audioDiscontinuity;
    audio.hopSampleCount = members.audioHopSamples;
    audio.windowStartSample = window.beginPosition();
    audio.windowEndSample = window.endPosition();
    if (members.audioOriginTimestampNs) {
        const auto delayNs = members.pcmAudioBuffer->resamplingDelayNs();
        auto timestamp = [&](uint64_t samplePosition) -> std::optional<uint64_t> {
            if (samplePosition > G_MAXUINT64 / 62500)
                return std::nullopt;
            const uint64_t offset = samplePosition * 62500;
            const uint64_t origin = *members.audioOriginTimestampNs;
            if (offset > G_MAXUINT64 - origin || origin + offset < delayNs)
                return std::nullopt;
            return origin + offset - delayNs;
        };
        const auto start = timestamp(audio.windowStartSample);
        const auto end = timestamp(audio.windowEndSample);
        if (start && end) {
            audio.windowStartTimestampNs = start;
            audio.windowEndTimestampNs = end;
        }
    }
    const auto execution = members.executeOpChain(context, GST_BASE_TRANSFORM_SINK_PAD(self));
    if (!execution) {
        opChainError = execution.error().info;
        opk::log::error("{}\n", execution.error().toString());
        GST_ERROR_OBJECT(self, "%s", execution.error().toString().c_str());
        return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}

static void gst_opkinfer_prompt_failure(GstOpkInfer *const self,
                                        const opk::PromptSnapshot &prompt,
                                        const std::string &reason) {
    GstStructure *const diagnostic = gst_structure_new("opk-prompt-failure-v1",
                                                       "boundary",
                                                       G_TYPE_STRING,
                                                       "opkinfer",
                                                       "session-id",
                                                       G_TYPE_STRING,
                                                       prompt.sessionId.c_str(),
                                                       "request-id",
                                                       G_TYPE_UINT64,
                                                       static_cast<guint64>(prompt.requestId()),
                                                       "revision",
                                                       G_TYPE_UINT64,
                                                       static_cast<guint64>(prompt.revision()),
                                                       "reason",
                                                       G_TYPE_STRING,
                                                       reason.c_str(),
                                                       nullptr);
    gst_element_post_message(GST_ELEMENT(self),
                             gst_message_new_element(GST_OBJECT(self), diagnostic));
}

static GstFlowReturn gst_opkinfer_publish_region(GstOpkInfer *const self,
                                                 GstBuffer *const buffer,
                                                 open_perception_kit::FrameResults &results,
                                                 const GstOpkInferRegionSnapshot &snapshot,
                                                 opk::op::OpChainContext *const context = nullptr) {
    const auto producer = open_perception_kit::makeProducerInfo(
        gst_opkinfer_region_output(self).producerId, "gstreamer/opkinfer", "inference-region");
    const auto inferId = std::string(gst_opkinfer_get_effective_inferId(self));
    const auto width = GST_VIDEO_INFO_WIDTH(&self->videoInfo);
    const auto height = GST_VIDEO_INFO_HEIGHT(&self->videoInfo);
    const auto frameId =
        context ? context->videoFrameId("pipelineVideoFrame", *producer)
                : opk::op::OpChainContext::appendVideoSource(
                      results, inferId, *producer, width, height, GST_BUFFER_PTS(buffer));
    opk::ImageInferenceMetadata image;
    image.frameId = frameId;
    image.frameWidth = width;
    image.frameHeight = height;
    image.cropX = snapshot.rect.x;
    image.cropY = snapshot.rect.y;
    image.width = snapshot.rect.width;
    image.height = snapshot.rect.height;
    open_perception_kit::metadata::InferenceRegionT payload;
    payload.layer =
        open_perception_kit::makeLayerInfo({.inferElementId = inferId, .producer = producer.get()});
    payload.space = open_perception_kit::makeImageSpace(image);
    payload.explicitly_configured = snapshot.explicitlyConfigured;
    size_t sourceMatches = 0;
    bool dimensionsMatch = false;
    results.for_each<open_perception_kit::metadata::FrameContextT>([&](const auto &source) {
        if (source.video && source.video->object && source.video->object->id == frameId) {
            ++sourceMatches;
            dimensionsMatch = source.video->original_width == static_cast<uint64_t>(width) &&
                              source.video->original_height == static_cast<uint64_t>(height);
        }
    });
    if (!frameId || sourceMatches != 1 || !dimensionsMatch ||
        !open_perception_kit::validImageSpace(payload.space.get()))
        return GST_FLOW_ERROR;
    results.add(std::move(payload));
    return GST_FLOW_OK;
}

/// Execute one mapped video frame against writable result metadata.
static GstFlowReturn
gst_opkinfer_process_video_frame(GstOpkInfer *self,
                                 GstBuffer *const buffer,
                                 const GstOpkInferRegionSnapshot &snapshot,
                                 const std::shared_ptr<opk::mediaio::VideoFrame> &sharedMediaFrame,
                                 const std::shared_ptr<const opk::PromptSnapshot> &prompt,
                                 open_perception_kit::FrameResults &frameResults,
                                 std::string &opChainError) {
    // Execute the op-chain with the provided context. The chain can read and mutate the
    // frame results and read the video frame, but not mutate the frame.
    opk::op::OpChainContext opChainContext;
    opChainContext.runtimeFilterUpdates = snapshot.filters;
    opChainContext.inputBindings = snapshot.bindings;
    opChainContext.inferenceRegion = snapshot.rect;
    opChainContext.inferenceInfo.inferElementId =
        std::string(gst_opkinfer_get_effective_inferId(self));

    opChainContext.frameResults = &frameResults;
    opChainContext.videoFrames["pipelineVideoFrame"] = sharedMediaFrame;
    opChainContext.prompt = prompt;

    const auto executeResult =
        self->runtimeMembers->executeOpChain(opChainContext, GST_BASE_TRANSFORM_SINK_PAD(self));
    if (!executeResult) {
        opChainError = executeResult.error().info;
        opk::log::error("{}\n", executeResult.error().toString());
        if (prompt) {
            gst_opkinfer_prompt_failure(self, *prompt, opChainError);
        }
        return GST_FLOW_CUSTOM_ERROR;
    }

    const auto published =
        gst_opkinfer_publish_region(self, buffer, frameResults, snapshot, &opChainContext);
    if (published != GST_FLOW_OK)
        opChainError = "Failed to publish inference region with a unique matching video source";
    return published;
}

/// Convert incoming audio and execute all complete windows in chronological order.
static GstFlowReturn gst_opkinfer_process_audio_buffer(GstOpkInfer *self, GstBuffer *buffer) {
    if (!self->runtimeMembers)
        return GST_FLOW_OK;
    auto &pending = self->runtimeMembers->pendingInvalidation;
    if (!pending.empty()) {
        if (!opk::result_invalidation_event::publish(
                GST_BASE_TRANSFORM_SRC_PAD(self),
                pending,
                self->runtimeMembers->forwardedFilterSources)) {
            if (gst::Tools::padIsFlushing(GST_BASE_TRANSFORM_SRC_PAD(self)))
                return GST_FLOW_FLUSHING;
            GST_ELEMENT_ERROR(
                self, STREAM, FAILED, ("Failed to deliver result invalidation"), (nullptr));
            return GST_FLOW_ERROR;
        }
        pending.clear();
    }
    if (!gst_opkinfer_is_active(self)) {
        self->runtimeMembers->resetAudio();
        return GST_FLOW_OK;
    }
    if (GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT) ||
        GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_GAP)) {
        self->runtimeMembers->resetAudio();
        if (GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_GAP))
            return GST_FLOW_OK;
    }
    // Anchor sample zero to source PTS, not arrival/processing time. Missing
    // initial PTS can be recovered from a later timestamp on the same stream.
    auto frame = opk::mediaio::gst::GstAudioFrame::mapGstBuffer(buffer, self->audioInfo);
    if (!frame) {
        GST_ELEMENT_ERROR(self, RESOURCE, READ, ("Failed to map PCM audio frame"), (nullptr));
        return GST_FLOW_ERROR;
    }
    const auto sampleRate = static_cast<uint64_t>(frame->sampleRate());
    auto elapsedNs =
        gst_util_uint64_scale(self->runtimeMembers->audioSourceFrames, GST_SECOND, sampleRate);
    if (frame->timestampNs() != opk::mediaio::InvalidTimestampNs) {
        const uint64_t presentationTimestampNs = frame->timestampNs();
        if (self->runtimeMembers->audioOriginTimestampNs &&
            elapsedNs <= G_MAXUINT64 - *self->runtimeMembers->audioOriginTimestampNs) {
            const auto expected = *self->runtimeMembers->audioOriginTimestampNs + elapsedNs;
            const auto difference = presentationTimestampNs > expected
                                        ? presentationTimestampNs - expected
                                        : expected - presentationTimestampNs;
            // Permit timestamp rounding of one source sample, but never stitch a gap.
            if (difference > (GST_SECOND + sampleRate - 1) / sampleRate) {
                self->runtimeMembers->resetAudio();
                elapsedNs = 0;
            }
        }
        if (!self->runtimeMembers->audioOriginTimestampNs && presentationTimestampNs >= elapsedNs)
            self->runtimeMembers->audioOriginTimestampNs = presentationTimestampNs - elapsedNs;
    }
    const auto sourceFrames = frame->sampleCount();
    bool inputBuffered = false;
    try {
        if (!self->runtimeMembers->pcmAudioBuffer)
            self->runtimeMembers->pcmAudioBuffer =
                std::make_unique<opk::PcmRingBuffer>(GstOpkInferMembers::audioBufferCapacity);
        inputBuffered = sourceFrames <= G_MAXUINT64 - self->runtimeMembers->audioSourceFrames &&
                        self->runtimeMembers->pcmAudioBuffer->feed(*frame);
    } catch (const std::exception &error) {
        GST_ERROR_OBJECT(self, "Audio buffering failed: %s", error.what());
    }
    frame.reset(); // Release the input mapping before mutating downstream metadata.
    if (!inputBuffered) {
        GST_ELEMENT_ERROR(self, STREAM, FORMAT, ("Failed to buffer input PCM audio"), (nullptr));
        return GST_FLOW_ERROR;
    }
    auto &pcmBuffer = *self->runtimeMembers->pcmAudioBuffer;
    self->runtimeMembers->audioSourceFrames += sourceFrames;
    GST_LOG_OBJECT(self,
                   "Buffered audio: retained=%zu end=%" G_GUINT64_FORMAT,
                   pcmBuffer.size(),
                   pcmBuffer.endPosition());
    auto &members = *self->runtimeMembers;
    if (members.nextAudioPosition < pcmBuffer.beginPosition()) {
        GST_ELEMENT_ERROR(self,
                          STREAM,
                          FAILED,
                          ("Audio input overwrote unprocessed samples; reduce input buffer size"),
                          (nullptr));
        return GST_FLOW_ERROR;
    }
    if (!opk::FrameResultsMeta::has(buffer)) {
        if (!opk::FrameResultsMeta::add(buffer))
            return GST_FLOW_ERROR;
    }
    // Source context describes this original buffer, not a model window that may
    // span several buffers. It remains useful when no complete window ran yet.
    const auto sourceContext =
        opk::FrameResultsMeta::mutate<GstFlowReturn>(buffer, [&](auto &results) {
            open_perception_kit::metadata::FrameContextT payload;
            const auto producer = open_perception_kit::makeProducerInfo(
                gst_opkinfer_producer_id(self) + "/@source", "gstreamer/opkinfer", "audio-source");
            payload.layer = open_perception_kit::makeLayerInfo(
                {.inferElementId = gst_opkinfer_get_effective_inferId(self),
                 .producer = producer.get()});
            payload.audio = std::make_unique<open_perception_kit::metadata::AudioFrameContextT>();
            payload.audio->object = open_perception_kit::makeObjectMeta();
            payload.audio->original_channels = GST_AUDIO_INFO_CHANNELS(&self->audioInfo);
            payload.audio->original_frequency = sampleRate;
            payload.audio->original_sample_count = sourceFrames;
            if (GST_BUFFER_PTS_IS_VALID(buffer))
                payload.audio->presentation_ts_ns = GST_BUFFER_PTS(buffer);
            results.add(std::move(payload));
            return GST_FLOW_OK;
        });
    if (!std::holds_alternative<GstFlowReturn>(sourceContext) ||
        std::get<GstFlowReturn>(sourceContext) != GST_FLOW_OK)
        return GST_FLOW_ERROR;
    // Consume complete windows in order, including multiple windows from one input buffer.
    // Audio scheduling deliberately bypasses the video QoS frame-dropping policy.
    const auto bindings = gst_opkinfer_input_bindings(self);
    while (pcmBuffer.endPosition() - members.nextAudioPosition >= members.audioWindowSamples) {
        const auto window = pcmBuffer.window(members.nextAudioPosition, members.audioWindowSamples);
        if (!window)
            return GST_FLOW_ERROR;
        std::string opChainError;
        const auto result = opk::FrameResultsMeta::mutate<GstFlowReturn>(
            buffer, [self, window = *window, &bindings, &opChainError](auto &frameResults) {
                return gst_opkinfer_process_audio_window(
                    self, window, bindings, frameResults, opChainError);
            });
        if (!std::holds_alternative<GstFlowReturn>(result) ||
            std::get<GstFlowReturn>(result) != GST_FLOW_OK) {
            GST_ELEMENT_ERROR(self,
                              STREAM,
                              FAILED,
                              ("Audio OpChain execution failed: %s",
                               std::holds_alternative<opk::MetaError>(result)
                                   ? "Failed to update FrameResults metadata."
                                   : opChainError.c_str()),
                              ("%s", self->opChainPath));
            return GST_FLOW_ERROR;
        }
        members.nextAudioPosition += members.audioHopSamples;
        members.audioDiscontinuity = false;
    }
    return GST_FLOW_OK;
}

static GstFlowReturn
gst_opkinfer_consume_prompt(GstOpkInfer *const self,
                            GstBuffer *const buffer,
                            std::shared_ptr<const opk::PromptSnapshot> &prompt) {
    const auto *const meta = opk::PromptInputsMeta::get(buffer);
    if (!meta) {
        return GST_FLOW_OK;
    }
    const auto snapshot = meta->snapshot;
    const bool destinationMatches = meta->targetElement == GST_OBJECT_NAME(self);
    const bool geometryMatches =
        meta->width == static_cast<guint>(GST_VIDEO_INFO_WIDTH(&self->videoInfo)) &&
        meta->height == static_cast<guint>(GST_VIDEO_INFO_HEIGHT(&self->videoInfo));
    if (!gst_buffer_remove_meta(buffer, const_cast<GstMeta *>(&meta->meta))) {
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Unable to consume prompt metadata"), (nullptr));
        return GST_FLOW_ERROR;
    }
    // Correlate routing and geometry errors with the revision held by this buffer.
    if (!snapshot || !snapshot->destination() || !destinationMatches) {
        if (snapshot) {
            gst_opkinfer_prompt_failure(self, *snapshot, "Invalid prompt destination");
        }
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Invalid prompt destination"), (nullptr));
        return GST_FLOW_ERROR;
    }
    const auto members = gst_opkinfer_prompt_runtime(self, snapshot->destinationGeneration);
    // A queued edit from a retired configuration cannot condition this frame.
    if (!members) {
        return GST_FLOW_OK;
    }
    if (!geometryMatches) {
        gst_opkinfer_prompt_failure(self, *snapshot, "Prompt media geometry changed after binding");
        GST_ELEMENT_ERROR(
            self, STREAM, FAILED, ("Prompt media geometry changed after binding"), (nullptr));
        return GST_FLOW_ERROR;
    }
    const auto *const destination = snapshot->destination();
    const auto valid = opk::validatePromptSnapshot(*snapshot);
    if (!valid ||
        (snapshot->payload && !members->opChain.acceptsPrompt(snapshot->payload->format(),
                                                              destination->inference_instance,
                                                              destination->source_name))) {
        const std::string reason =
            valid ? "Prompt targets an unsupported payload format or inference/source binding"
                  : valid.error().info;
        gst_opkinfer_prompt_failure(self, *snapshot, reason);
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("%s", reason.c_str()), (nullptr));
        return GST_FLOW_ERROR;
    }
    if (snapshot->payload) {
        prompt = snapshot;
    }
    return GST_FLOW_OK;
}

static GstFlowReturn gst_opkinfer_publish_skipped_region(
    GstOpkInfer *const self, GstBuffer *const buffer, const GstOpkInferRegionSnapshot &snapshot) {
    const auto result = opk::FrameResultsMeta::mutate<GstFlowReturn>(buffer, [&](auto &results) {
        return gst_opkinfer_publish_region(self, buffer, results, snapshot);
    });
    if (std::holds_alternative<GstFlowReturn>(result) &&
        std::get<GstFlowReturn>(result) == GST_FLOW_OK)
        return GST_FLOW_OK;
    GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Failed to publish inference region"), (nullptr));
    return GST_FLOW_ERROR;
}

/// Apply video QoS policy, map the frame, and run inference when scheduled.
static GstFlowReturn gst_opkinfer_process_video_buffer(GstOpkInfer *self, GstBuffer *buffer) {
    const GstClockTime runningTime = GST_BUFFER_PTS_IS_VALID(buffer)
                                         ? gst_segment_to_running_time(&self->parent.segment,
                                                                       GST_FORMAT_TIME,
                                                                       GST_BUFFER_PTS(buffer))
                                         : GST_CLOCK_TIME_NONE;
    // One boundary snapshot: active/cadence and ROI/inputs cannot disagree if a
    // property changes while identity or prompt metadata is being prepared.
    g_autoptr(GMutexLocker) boundaryLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
    const auto framePolicy = gst_opkinfer_get_frame_policy_unlocked(self, runningTime);
    const auto resolved = self->region.accepted.resolve(self->region.width, self->region.height);
    const auto configured = self->region.accepted.explicitlyConfigured;
    const auto bindings = self->inputBindings;
    const auto filters =
        self->runtimeMembers ? self->runtimeMembers->runtimeFilterUpdates : nullptr;
    const auto roiGeometryChanged = std::exchange(self->region.roiGeometryChanged, false);
    const auto regionSnapshotChanged = std::exchange(self->region.regionSnapshotChanged, false);
    const auto sourceBasisChanged = std::exchange(self->region.sourceBasisChanged, false);
    auto changedConsumers = std::move(self->region.changedConsumers);
    self->region.changedConsumers.clear();
    g_clear_pointer(&boundaryLock, g_mutex_locker_free);

    // Identity belongs to the buffer, even when inference is inactive or skipped.
    try {
        if (!opk::FrameResultsMeta::has(buffer) && !opk::FrameResultsMeta::add(buffer))
            throw std::runtime_error("Failed to attach FrameResultsMeta");
        const auto existingId = open_perception_kit::frameId(*opk::FrameResultsMeta::read(buffer));
        if (existingId) {
            // Preserve upstream numbering and avoid reuse if an unidentified frame follows.
            if (*existingId == G_MAXUINT64)
                self->frameIdsExhausted = TRUE;
            else
                self->nextFrameId = std::max(self->nextFrameId, *existingId + 1);
        } else {
            if (self->frameIdsExhausted)
                throw std::overflow_error("Frame ID sequence exhausted");
            const auto assigned = opk::FrameResultsMeta::mutate<bool>(buffer, [&](auto &results) {
                open_perception_kit::metadata::FrameIdentityT identity;
                identity.frame_id = self->nextFrameId;
                results.add(std::move(identity));
                return true;
            });
            if (!std::holds_alternative<bool>(assigned))
                throw std::runtime_error("Failed to attach frame ID");
            if (self->nextFrameId == G_MAXUINT64)
                self->frameIdsExhausted = TRUE;
            else
                ++self->nextFrameId;
        }
    } catch (const std::exception &error) {
        GST_ELEMENT_ERROR(
            self, STREAM, FAILED, ("Failed to identify frame: %s", error.what()), (nullptr));
        return GST_FLOW_ERROR;
    }
    std::shared_ptr<const opk::PromptSnapshot> prompt;
    const auto consumed = gst_opkinfer_consume_prompt(self, buffer, prompt);
    if (consumed != GST_FLOW_OK) {
        return consumed;
    }
    if (!resolved || !self->runtimeMembers) {
        GST_ELEMENT_ERROR(self,
                          RESOURCE,
                          SETTINGS,
                          ("Invalid ROI or missing runtime at video boundary"),
                          (nullptr));
        return GST_FLOW_ERROR;
    }
    const GstOpkInferRegionSnapshot snapshot{
        *resolved, configured, framePolicy.active, bindings, filters};
    auto &members = *self->runtimeMembers;
    members.appliedInputBindings = snapshot.bindings;
    const auto scope = sourceBasisChanged   ? opk::op::ImageInvalidationScope::SourceBasis
                       : roiGeometryChanged ? opk::op::ImageInvalidationScope::LocalRoi
                                            : opk::op::ImageInvalidationScope::DependenciesOnly;
    if (sourceBasisChanged || roiGeometryChanged || regionSnapshotChanged)
        opk::result_invalidation_event::append(members.pendingInvalidation,
                                               gst_opkinfer_region_output(self));
    if (sourceBasisChanged || roiGeometryChanged || regionSnapshotChanged ||
        !changedConsumers.empty())
        members.pendingInvalidation =
            members.opChain.invalidateImageState(std::move(members.pendingInvalidation),
                                                 gst_opkinfer_get_effective_inferId(self),
                                                 opk::inputBindingValues(snapshot.bindings),
                                                 scope,
                                                 changedConsumers);
    for (const auto &output :
         members.opChain.observeInputFilters(*opk::FrameResultsMeta::read(buffer),
                                             gst_opkinfer_get_effective_inferId(self),
                                             opk::inputBindingValues(snapshot.bindings)))
        opk::result_invalidation_event::append(members.pendingInvalidation, output);
    if (!members.pendingInvalidation.empty()) {
        auto declarations = members.forwardedFilterSources;
        for (auto &[producer, sources] :
             members.opChain.currentFilterSources(gst_opkinfer_get_effective_inferId(self),
                                                  opk::inputBindingValues(snapshot.bindings),
                                                  snapshot.filters))
            declarations.insert_or_assign(producer, std::move(sources));
        if (!opk::result_invalidation_event::publish(
                GST_BASE_TRANSFORM_SRC_PAD(self), members.pendingInvalidation, declarations)) {
            if (gst::Tools::padIsFlushing(GST_BASE_TRANSFORM_SRC_PAD(self)) ||
                gst::Tools::padIsFlushing(GST_BASE_TRANSFORM_SINK_PAD(self)))
                return GST_FLOW_FLUSHING;
            GST_ELEMENT_ERROR(
                self, STREAM, FAILED, ("Failed to deliver result invalidation"), (nullptr));
            return GST_FLOW_ERROR;
        }
        members.pendingInvalidation.clear(); // GstPad now owns replay and the buffer barrier.
    }
    if (!snapshot.active)
        return gst_opkinfer_publish_skipped_region(self, buffer, snapshot);

    const bool measure = GST_CLOCK_TIME_IS_VALID(framePolicy.frameStartedAt);
    if (framePolicy.skipInference) {
        const auto published = gst_opkinfer_publish_skipped_region(self, buffer, snapshot);
        if (published != GST_FLOW_OK)
            return published;
        GST_OBJECT_LOCK(self);
        if (framePolicy.qosGeneration != self->qosGeneration) {
            GST_OBJECT_UNLOCK(self);
            return GST_FLOW_OK;
        }
        if (!framePolicy.legacyQos) {
            if (measure)
                self->adaptive.finishFrame(framePolicy.frameStartedAt, gst_util_get_timestamp());
            GST_OBJECT_UNLOCK(self);
            return GST_FLOW_OK;
        }
        const guint64 processed = self->qosProcessed;
        const guint64 dropped = ++self->qosDropped;
        GST_OBJECT_UNLOCK(self);

        // Report the QoS action while returning OK so the video buffer still flows.
        GstMessage *message = gst_message_new_qos(
            GST_OBJECT(self),
            FALSE,
            runningTime,
            gst_segment_to_stream_time(
                &self->parent.segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer)),
            GST_BUFFER_PTS_IS_VALID(buffer) ? GST_BUFFER_PTS(buffer) : framePolicy.qosTimestamp,
            GST_BUFFER_DURATION(buffer));
        gst_message_set_qos_values(
            message, framePolicy.qosJitter, framePolicy.qosProportion, GST_FORMAT_PERCENT_MAX);
        gst_message_set_qos_stats(message, GST_FORMAT_BUFFERS, processed, dropped);
        gst_element_post_message(GST_ELEMENT(self), message);
        return GST_FLOW_OK;
    }

    const GstClockTime processingStartedAt =
        framePolicy.legacyQos ? gst_util_get_timestamp() : GST_CLOCK_TIME_NONE;

    bool startedInferenceTimer = false;
    if (measure) {
        GST_OBJECT_LOCK(self);
        startedInferenceTimer = framePolicy.qosGeneration == self->qosGeneration;
        if (startedInferenceTimer)
            self->adaptive.beginInference(gst_util_get_timestamp());
        GST_OBJECT_UNLOCK(self);
    }

    const auto cancelInferenceTiming = [self, startedInferenceTimer] {
        if (startedInferenceTimer) {
            GST_OBJECT_LOCK(self);
            self->adaptive.cancelInference();
            GST_OBJECT_UNLOCK(self);
        }
    };

    // Retain after attaching FrameResultsMeta: the extra reference prevents adding metadata.
    const auto sharedMediaFrame = gst_opkinfer_retain_video_frame(self, buffer);
    if (!sharedMediaFrame) {
        cancelInferenceTiming();
        return GST_FLOW_ERROR;
    }

    std::string opChainError;
    const auto mutationResult = opk::FrameResultsMeta::mutate<GstFlowReturn>(
        buffer,
        [self, buffer, &snapshot, &sharedMediaFrame, &prompt, &opChainError](auto &frameResults) {
            return gst_opkinfer_process_video_frame(
                self, buffer, snapshot, sharedMediaFrame, prompt, frameResults, opChainError);
        });

    if ((std::holds_alternative<GstFlowReturn>(mutationResult) &&
         std::get<GstFlowReturn>(mutationResult) != GST_FLOW_OK) ||
        std::holds_alternative<opk::MetaError>(mutationResult)) {
        cancelInferenceTiming();
        GST_ELEMENT_ERROR(self,
                          RESOURCE,
                          FAILED,
                          ("Error while executing op-chain: %s",
                           std::holds_alternative<opk::MetaError>(mutationResult)
                               ? "Failed to update FrameResults metadata."
                               : opChainError.c_str()),
                          ("%s", self->opChainPath));
        return GST_FLOW_ERROR;
    }

    if (!startedInferenceTimer && !framePolicy.legacyQos)
        return GST_FLOW_OK;

    const auto finishedAt = gst_util_get_timestamp();
    GST_OBJECT_LOCK(self);
    if (framePolicy.qosGeneration != self->qosGeneration) {
        if (startedInferenceTimer)
            self->adaptive.finishInference(finishedAt);
        GST_OBJECT_UNLOCK(self);
        return GST_FLOW_OK;
    }
    if (startedInferenceTimer)
        self->adaptive.finishFrame(framePolicy.frameStartedAt, finishedAt);
    if (framePolicy.legacyQos) {
        ++self->qosProcessed;
        const auto processingLatency = finishedAt - processingStartedAt;
        GstClockTime frameDuration = GST_BUFFER_DURATION(buffer);
        if (GST_VIDEO_INFO_FPS_N(&self->videoInfo) > 0 &&
            GST_VIDEO_INFO_FPS_D(&self->videoInfo) > 0) {
            frameDuration = gst_util_uint64_scale(GST_SECOND,
                                                  GST_VIDEO_INFO_FPS_D(&self->videoInfo),
                                                  GST_VIDEO_INFO_FPS_N(&self->videoInfo));
        }
        if (GST_CLOCK_TIME_IS_VALID(frameDuration) && frameDuration > 0 &&
            processingLatency > frameDuration) {
            // Integer division already rounds down for nonmultiples. Subtracting one nanosecond
            // only changes exact multiples, treating a frame due exactly at completion as on time.
            self->processingSkipFrames = (processingLatency - 1) / frameDuration;
        }
    }
    GST_OBJECT_UNLOCK(self);

    return GST_FLOW_OK;
}

static GstFlowReturn gst_opkinfer_transform_ip(GstBaseTransform *selfInParentType,
                                               GstBuffer *buffer) {
    auto *self = GST_OPKINFER(selfInParentType);
    const opk::log::ScopedStageLog stageLog(self->runtimeMembers ? self->runtimeMembers->logStage
                                                                 : nullptr);
    try {
        if (g_atomic_int_get(&self->isAudio))
            return gst_opkinfer_process_audio_buffer(self, buffer);
        return gst_opkinfer_process_video_buffer(self, buffer);
    } catch (const std::exception &error) {
        {
            g_autoptr(GMutexLocker) lock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
            self->adaptive.cancelInference();
        }
        GST_ELEMENT_ERROR(
            self, RESOURCE, FAILED, ("Failed to process buffer: %s", error.what()), (nullptr));
        return GST_FLOW_ERROR;
    }
}

// ---------------- properties & class init ----------------

namespace {

enum class PropertyId : guint {
    Reserved = 0,
    OpChainPath,
    ModelActive,
    InferId = 4, // ID 3 belonged to the removed format property.
    QosEnabled,
    QosAcceptedEventsDebug,
    CopyInput,
    AudioHopSamples,
    AutoActivateModelDependencies,
    InputBindings,
    PromptGeneration,
    MembersSupportingDetectionFilter,
    AdaptiveEnabled,
    TargetFps,
    MaxInferenceN,
    ManualInferenceN,
    CurrentInferenceN,
    Roi,
};

} // namespace

// Caller holds the object lock. Rejection changes nothing, including startup errors and resets.
static opk::Result<void>
gst_opkinfer_configure_region_unlocked(GstOpkInfer *const self,
                                       const opk::InferenceRegion &requested) {
    auto &control = self->region;
    if (control.audio && requested.explicitlyConfigured)
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidData, "roi is not supported for audio"));
    bool changed = !requested.sameGeometry(control.accepted);
    if (control.width && control.height) {
        const auto pixels = requested.resolve(control.width, control.height);
        if (!pixels)
            return tl::unexpected(pixels.error());
        const auto previous = control.accepted.resolve(control.width, control.height);
        if (previous)
            changed = pixels->x != previous->x || pixels->y != previous->y ||
                       pixels->width != previous->width || pixels->height != previous->height;
    }
    if (self->runtimeMembers) {
        const auto valid = self->runtimeMembers->opChain.validateInferenceRegion(
            requested, control.width, control.height);
        if (!valid)
            return tl::unexpected(valid.error());
    }
    control.regionSnapshotChanged |=
        changed || control.accepted.explicitlyConfigured != requested.explicitlyConfigured;
    control.accepted = requested;
    control.startupError.clear();
    control.roiGeometryChanged |= changed;
    return {};
}

static GstStructure *gst_opkinfer_input_error(const char *const code, const char *const message) {
    return gst_structure_new("opk-input-result",
                             "status",
                             G_TYPE_STRING,
                             "rejected",
                             "error-code",
                             G_TYPE_STRING,
                             code,
                             "message",
                             G_TYPE_STRING,
                             message,
                             nullptr);
}

// Borrowed request; caller owns the returned structure. No state-transition lock or Op execution.
static GstStructure *gst_opkinfer_input_request(GstOpkInfer *const self,
                                                const GstStructure *const request) {
    try {
        if (!request || !gst_structure_has_name(request, "opk-input-request"))
            return gst_opkinfer_input_error("invalid-request", "Expected opk-input-request");
        for (int index = 0; index < gst_structure_n_fields(request); ++index) {
            const std::string_view field = gst_structure_nth_field_name(request, index);
            if (field != "operation" && field != "port" && field != "value-json" &&
                field != "expected-source-width" && field != "expected-source-height")
                return gst_opkinfer_input_error("invalid-request", "Unknown request field");
        }
        const char *const port = gst_structure_get_string(request, "port");
        if (!port || std::string_view(port) != "roi")
            return gst_opkinfer_input_error("unsupported-port", "Only the roi input is supported");
        const char *const operation = gst_structure_get_string(request, "operation");
        if (!operation ||
            (std::string_view(operation) != "get" && std::string_view(operation) != "set"))
            return gst_opkinfer_input_error("invalid-operation", "Expected get or set");
        const bool set = std::string_view(operation) == "set";
        const bool hasValue = gst_structure_has_field(request, "value-json");
        const char *const value = gst_structure_get_string(request, "value-json");
        if (set && (!hasValue || !value))
            return gst_opkinfer_input_error(
                "missing-value", "SET requires a value-json string, including null for reset");
        if (!set && hasValue)
            return gst_opkinfer_input_error("invalid-request", "GET must not contain a value");
        const bool hasWidth = gst_structure_has_field(request, "expected-source-width");
        const bool hasHeight = gst_structure_has_field(request, "expected-source-height");
        guint width = 0, height = 0;
        if ((hasWidth || hasHeight) &&
            (!set || !hasWidth || !hasHeight ||
             !gst_structure_get_uint(request, "expected-source-width", &width) ||
             !gst_structure_get_uint(request, "expected-source-height", &height) || !width ||
             !height))
            return gst_opkinfer_input_error(
                "invalid-source", "Expected positive guint source width and height on SET");
        const auto requested = opk::InferenceRegion::parse(value);
        if (!requested)
            return gst_opkinfer_input_error("invalid-value", "Invalid ROI JSON or rectangle");
        if (set && requested->units == opk::InferenceRegion::Units::Pixels && !hasWidth)
            return gst_opkinfer_input_error("invalid-source",
                                            "Pixel SET requires expected source dimensions");

        // Resolving the hierarchy takes object locks itself, including this element's.
        const auto producerId = gst_opkinfer_region_output(self).producerId;
        g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
        const auto &control = self->region;
        const bool sourceKnown = !control.audio && control.width && control.height;
        if (set && requested->explicitlyConfigured) {
            if (control.audio)
                return gst_opkinfer_input_error("unsupported-media",
                                                "ROI is not supported for audio");
            if (!sourceKnown)
                return gst_opkinfer_input_error("source-unavailable",
                                                "SET requires negotiated video dimensions");
            if (hasWidth && (width != control.width || height != control.height))
                return gst_opkinfer_input_error("source-mismatch",
                                                "Source dimensions have changed");
        }
        // Allocate/canonicalize before committing. Capture the response under the same lock,
        // never by setting a property and reading it back after a concurrent writer.
        const auto canonical = (set ? *requested : control.accepted).json();
        const bool valueChanged = set && canonical != control.accepted.json();
        g_autoptr(GstStructure) response =
            gst_structure_new("opk-input-result",
                              "status",
                              G_TYPE_STRING,
                              set ? "accepted" : "snapshot",
                              "value-json",
                              G_TYPE_STRING,
                              canonical.c_str(),
                              "source-known",
                              G_TYPE_BOOLEAN,
                              sourceKnown,
                              "source-width",
                              G_TYPE_UINT,
                              sourceKnown ? control.width : 0U,
                              "source-height",
                              G_TYPE_UINT,
                              sourceKnown ? control.height : 0U,
                              "producer-id",
                              G_TYPE_STRING,
                              producerId.c_str(),
                              "infer-id",
                              G_TYPE_STRING,
                              gst_opkinfer_get_effective_inferId(self),
                              nullptr);
        if (set) {
            const auto configured = gst_opkinfer_configure_region_unlocked(self, *requested);
            if (!configured)
                return gst_opkinfer_input_error("invalid-value",
                                                configured.error().info.c_str());
        }
        g_clear_pointer(&objectLock, g_mutex_locker_free);
        if (valueChanged)
            g_object_notify(G_OBJECT(self), "roi");
        return std::exchange(response, nullptr);
    } catch (...) {
        return gst_opkinfer_input_error("internal-error", "Input request failed");
    }
}

static void gst_opkinfer_set_property(GObject *selfInParentType,
                                      guint propertyId,
                                      const GValue *value,
                                      GParamSpec *propertySpec) {
    auto *self = reinterpret_cast<GstOpkInfer *>(selfInParentType);
    const gst::PropertyGuard propertyGuard(GST_ELEMENT(self), propertySpec);
    if (!propertyGuard.isChangeAllowed())
        return;
    switch (static_cast<PropertyId>(propertyId)) {
    case PropertyId::Roi: {
        const auto requested = opk::InferenceRegion::parse(g_value_get_string(value));
        std::string error = requested ? "" : requested.error().info;
        {
            g_autoptr(GMutexLocker) objectLock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(self));
            if (requested) {
                const auto configured = gst_opkinfer_configure_region_unlocked(self, *requested);
                if (!configured)
                    error = configured.error().info;
            }
            if (!error.empty() && !self->runtimeMembers)
                self->region.startupError = error;
        }
        if (!error.empty())
            GST_ELEMENT_WARNING(self,
                                RESOURCE,
                                SETTINGS,
                                ("%s", error.c_str()),
                                ("Previous accepted ROI is unchanged"));
        break;
    }
    case PropertyId::InputBindings: {
        auto bindings = opk::parseInputBindings(g_value_get_string(value));
        if (!bindings) {
            GST_WARNING_OBJECT(self, "Invalid input-bindings JSON; connection state unchanged");
            gst_opkinfer_push_model_registration(self);
            break;
        }
        GST_OBJECT_LOCK(self);
        if (self->runtimeMembers &&
            !self->runtimeMembers->opChain.validateInputBindings(*bindings)) {
            GST_OBJECT_UNLOCK(self);
            GST_WARNING_OBJECT(self,
                               "Input binding must name a declared external consumer/type input");
            gst_opkinfer_push_model_registration(self);
            break;
        }
        if (self->runtimeMembers) {
            const auto &chain = self->runtimeMembers->opChain;
            const auto inferId = gst_opkinfer_get_effective_inferId(self);
            const auto oldInputs =
                chain.getRequiredInputs(inferId, opk::inputBindingValues(self->inputBindings));
            const auto newInputs = chain.getRequiredInputs(inferId, *bindings);
            for (size_t index = 0; index < oldInputs.size(); ++index)
                if (oldInputs[index].producerId != newInputs[index].producerId &&
                    std::ranges::find(self->region.changedConsumers, oldInputs[index].consumerId) ==
                        self->region.changedConsumers.end())
                    self->region.changedConsumers.push_back(oldInputs[index].consumerId);
        }
        if (opk::inputBindingValues(self->inputBindings) != *bindings)
            self->inputBindings =
                std::make_shared<const std::vector<opk::InputBinding>>(std::move(*bindings));
        GST_OBJECT_UNLOCK(self);
        gst_opkinfer_push_model_registration(self);
        if (gst_opkinfer_is_active(self))
            gst_opkinfer_emit_result_requirements(self);
        break;
    }
    case PropertyId::CopyInput:
        g_atomic_int_set(&self->copyInput, g_value_get_boolean(value));
        gst_base_transform_reconfigure_src(GST_BASE_TRANSFORM(self));
        break;
    case PropertyId::OpChainPath: {
        // Setting the same path explicitly reinstalls the descriptor. A normal restart preserves
        // it.
        static std::atomic<guint64> nextGeneration{1};
        GST_OBJECT_LOCK(self);
        self->promptGeneration = nextGeneration.fetch_add(1, std::memory_order_relaxed);
        g_free(self->opChainPath);
        self->opChainPath = g_value_dup_string(value);
        GST_OBJECT_UNLOCK(self);
        break;
    }
    case PropertyId::AutoActivateModelDependencies:
        g_atomic_int_set(&self->autoActivateModelDependencies, g_value_get_boolean(value));
        break;
    case PropertyId::ModelActive: {
        gboolean activeChanged = FALSE;
        gboolean emitContentRequirements = FALSE;
        const gboolean active = g_value_get_boolean(value);
        GST_OBJECT_LOCK(self);
        activeChanged = self->active != active;
        emitContentRequirements = !self->active && active;
        self->active = active;
        const bool resetQos = !active || (activeChanged && self->adaptive.enabled);
        const bool strideChanged = resetQos && gst_opkinfer_reset_qos_unlocked(self);
        GST_OBJECT_UNLOCK(self);
        if (activeChanged)
            gst_opkinfer_push_model_registration(self);
        if (emitContentRequirements)
            gst_opkinfer_emit_result_requirements(self);
        gst_opkinfer_notify_stride_change(self, strideChanged);
        break;
    }
    case PropertyId::InferId:
        GST_OBJECT_LOCK(self);
        g_free(self->inferId);
        self->inferId = g_value_dup_string(value);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::AudioHopSamples:
        GST_OBJECT_LOCK(self);
        self->audioHopSamples = g_value_get_uint(value);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::QosEnabled:
        GST_OBJECT_LOCK(self);
        self->qosEnabled = g_value_get_boolean(value);
        if (!self->qosEnabled && !self->adaptive.enabled)
            gst_opkinfer_reset_qos_unlocked(self);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::AdaptiveEnabled: {
        const bool enabled = g_value_get_boolean(value);
        GST_OBJECT_LOCK(self);
        const guint previousN = gst_opkinfer_current_stride_unlocked(self);
        if (self->adaptive.enabled != enabled) {
            self->adaptive.enabled = enabled;
            gst_opkinfer_reset_qos_unlocked(self);
        }
        const bool strideChanged = gst_opkinfer_current_stride_unlocked(self) != previousN;
        GST_OBJECT_UNLOCK(self);
        gst_opkinfer_notify_stride_change(self, strideChanged);
        break;
    }
    case PropertyId::TargetFps: {
        const auto fps = g_value_get_double(value);
        if (!std::isfinite(fps) || fps <= 0.0) {
            GST_WARNING_OBJECT(self, "target-fps must be finite and positive");
            break;
        }
        GST_OBJECT_LOCK(self);
        self->adaptive.targetFps = fps;
        GST_OBJECT_UNLOCK(self);
        break;
    }
    case PropertyId::MaxInferenceN:
        GST_OBJECT_LOCK(self);
        self->adaptive.maxN = g_value_get_uint(value);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::ManualInferenceN: {
        const auto manualN = g_value_get_uint(value);
        GST_OBJECT_LOCK(self);
        const guint previousN = gst_opkinfer_current_stride_unlocked(self);
        if (self->adaptive.enabled && (self->adaptive.manualN != manualN || manualN == 0))
            gst_opkinfer_reset_qos_unlocked(self);
        self->adaptive.manualN = manualN;
        const bool strideChanged = gst_opkinfer_current_stride_unlocked(self) != previousN;
        GST_OBJECT_UNLOCK(self);
        gst_opkinfer_notify_stride_change(self, strideChanged);
        break;
    }
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(selfInParentType, propertyId, propertySpec);
    }
}

static GStrv gst_opkinfer_get_members_supporting_detection_filter(GstOpkInfer *self) {
    const auto members = gst_opkinfer_get_members(self);
    g_autoptr(GStrvBuilder) memberIds = g_strv_builder_new();
    if (members) {
        for (const auto &id : members->opChain.membersSupportingDetectionFilter()) {
            g_strv_builder_add(memberIds, id.c_str());
        }
    }
    return g_strv_builder_end(memberIds);
}

static void gst_opkinfer_get_property(GObject *selfInParentType,
                                      guint propertyId,
                                      GValue *value,
                                      GParamSpec *propertySpec) {
    auto *self = reinterpret_cast<GstOpkInfer *>(selfInParentType);
    switch (static_cast<PropertyId>(propertyId)) {
    case PropertyId::MembersSupportingDetectionFilter:
        g_value_take_boxed(
            value,
            static_cast<gpointer>(gst_opkinfer_get_members_supporting_detection_filter(self)));
        break;
    case PropertyId::Roi:
        GST_OBJECT_LOCK(self);
        g_value_set_string(value, self->region.accepted.json().c_str());
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::InputBindings: {
        auto encoded = nlohmann::json::array();
        const auto bindings = gst_opkinfer_input_bindings(self);
        for (const auto &binding : opk::inputBindingValues(bindings))
            encoded.push_back({{"consumerId", binding.consumerId},
                               {"inputId", binding.inputId},
                               {"payloadType", binding.payloadType},
                               {"producerId", binding.producerId}});
        g_value_set_string(value, encoded.dump().c_str());
        break;
    }
    case PropertyId::CopyInput:
        g_value_set_boolean(value, g_atomic_int_get(&self->copyInput));
        break;
    case PropertyId::PromptGeneration:
        GST_OBJECT_LOCK(self);
        g_value_set_uint64(value, self->promptGeneration);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::OpChainPath:
        GST_OBJECT_LOCK(self);
        g_value_set_string(value, self->opChainPath);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::AutoActivateModelDependencies:
        g_value_set_boolean(value, g_atomic_int_get(&self->autoActivateModelDependencies));
        break;
    case PropertyId::ModelActive:
        g_value_set_boolean(value, gst_opkinfer_is_active(self));
        break;
    case PropertyId::InferId:
        GST_OBJECT_LOCK(self);
        g_value_set_string(value, gst_opkinfer_get_effective_inferId(self));
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::AudioHopSamples:
        GST_OBJECT_LOCK(self);
        g_value_set_uint(value, self->audioHopSamples);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::QosEnabled:
        GST_OBJECT_LOCK(self);
        g_value_set_boolean(value, self->qosEnabled);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::QosAcceptedEventsDebug:
        GST_OBJECT_LOCK(self);
        g_value_set_uint64(value, self->qosAcceptedEventsDebug);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::AdaptiveEnabled:
        GST_OBJECT_LOCK(self);
        g_value_set_boolean(value, self->adaptive.enabled);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::TargetFps:
        GST_OBJECT_LOCK(self);
        g_value_set_double(value, self->adaptive.targetFps);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::MaxInferenceN:
        GST_OBJECT_LOCK(self);
        g_value_set_uint(value, self->adaptive.maxN);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::ManualInferenceN:
        GST_OBJECT_LOCK(self);
        g_value_set_uint(value, self->adaptive.manualN);
        GST_OBJECT_UNLOCK(self);
        break;
    case PropertyId::CurrentInferenceN:
        GST_OBJECT_LOCK(self);
        g_value_set_uint(value, gst_opkinfer_current_stride_unlocked(self));
        GST_OBJECT_UNLOCK(self);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(selfInParentType, propertyId, propertySpec);
    }
}

static void gst_opkinfer_finalize(GObject *selfInParentType) {
    auto *self = reinterpret_cast<GstOpkInfer *>(selfInParentType);

    std::destroy_at(&self->adaptive);
    std::destroy_at(&self->runtimeMembers);
    std::destroy_at(&self->inputBindings);
    std::destroy_at(&self->region);
    g_clear_pointer(&self->opChainPath, g_free);
    g_clear_pointer(&self->inferId, g_free);

    G_OBJECT_CLASS(gst_opkinfer_parent_class)->finalize(selfInParentType);
}

static gchar *gst_opkinfer_set_detection_filter(GstOpkInfer *self,
                                                const gchar *memberId,
                                                const gchar *filterScript,
                                                const gchar *parameters) {
    const auto members = gst_opkinfer_get_members(self);
    if (!members || !memberId ||
        !std::ranges::any_of(members->opChain.membersSupportingDetectionFilter(),
                             [memberId](const auto &id) { return id == memberId; }))
        return g_strdup("Choose a box-consuming controller in the active OpChain");
    return opk::setDetectionFilter(
        GST_OBJECT(self), members->runtimeFilterUpdates, memberId, filterScript, parameters, [&] {
            return self->runtimeMembers == members;
        });
}

static void gst_opkinfer_class_init(GstOpkInferClass *inferClass) {
    GObjectClass *objectClass = G_OBJECT_CLASS(inferClass);
    GstElementClass *elementClass = GST_ELEMENT_CLASS(inferClass);
    GstBaseTransformClass *baseTransformClass = GST_BASE_TRANSFORM_CLASS(inferClass);

    objectClass->set_property = gst_opkinfer_set_property;
    objectClass->get_property = gst_opkinfer_get_property;
    objectClass->finalize = gst_opkinfer_finalize;

    g_signal_new_class_handler("validate-prompt-edit",
                               G_TYPE_FROM_CLASS(inferClass),
                               static_cast<GSignalFlags>(G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION),
                               G_CALLBACK(gst_opkinfer_validate_prompt),
                               nullptr,
                               nullptr,
                               g_cclosure_marshal_generic,
                               G_TYPE_STRING,
                               1,
                               opk::PromptInputsMeta::snapshotType() | G_SIGNAL_TYPE_STATIC_SCOPE);

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::PromptGeneration),
        g_param_spec_uint64("prompt-generation",
                            "Prompt generation",
                            "Identity of the current OpChain installation",
                            0,
                            G_MAXUINT64,
                            0,
                            static_cast<GParamFlags>(G_PARAM_READABLE | G_PARAM_STATIC_STRINGS)));

    g_signal_new_class_handler("prompt-capabilities",
                               G_TYPE_FROM_CLASS(inferClass),
                               static_cast<GSignalFlags>(G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION),
                               G_CALLBACK(gst_opkinfer_prompt_capabilities),
                               nullptr,
                               nullptr,
                               g_cclosure_marshal_generic,
                               G_TYPE_STRING,
                               2,
                               G_TYPE_STRING,
                               G_TYPE_STRING);
    opk::registerDetectionFilterControls(
        objectClass,
        static_cast<guint>(PropertyId::MembersSupportingDetectionFilter),
        G_CALLBACK(gst_opkinfer_set_detection_filter));

    g_signal_new_class_handler("input-request",
                               G_TYPE_FROM_CLASS(inferClass),
                               static_cast<GSignalFlags>(G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION),
                               G_CALLBACK(gst_opkinfer_input_request),
                               nullptr,
                               nullptr,
                               g_cclosure_marshal_generic,
                               GST_TYPE_STRUCTURE,
                               1,
                               GST_TYPE_STRUCTURE);

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::Roi),
        g_param_spec_string(
            "roi",
            "Inference region",
            "Rectangular JSON {x,y,width,height}, optional units: normalized (default) or pixels; "
            "pixels require source-frame integers; null resets full frame; "
            "independent bounded positive extents; atomic at video buffer boundaries; Changeable "
            "while playing",
            "null",
            static_cast<GParamFlags>(G_PARAM_READWRITE | GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::InputBindings),
        g_param_spec_string(
            "input-bindings",
            "Input connections",
            "JSON array of consumerId, inputId, payloadType and concrete producerId connections; "
            "Changeable while playing",
            "[]",
            static_cast<GParamFlags>(G_PARAM_READWRITE | GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::OpChainPath),
        g_param_spec_string(
            "opchain-path",
            "OpChain path",
            "Path to OpChain setup JSON"
            "; Set in NULL or READY; restart via READY required because the OpChain is loaded at "
            "start",
            nullptr,
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_READY)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::ModelActive),
        g_param_spec_boolean("active",
                             "Active",
                             "Do or not do"
                             "; Changeable while playing; model loading still happens at startup",
                             true,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::AutoActivateModelDependencies),
        g_param_spec_boolean("auto-activate-model-dependencies",
                             "Auto-activate model dependencies",
                             "Activate upstream content providers when enabled"
                             "; Disable for manual provider selection; Set in NULL or READY",
                             true,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_READY)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::InferId),
        g_param_spec_string(
            "infer-id",
            "ID of the inference element",
            "ID of the inference element (used in Plumber to identify the layers. "
            "Defaults to the name property of the element)"
            "; Set in NULL or READY; restart via READY required because result producer identity "
            "must remain stable while processing",
            "",
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_READY)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::QosEnabled),
        g_param_spec_boolean("qos-enabled",
                             "QoS enabled",
                             "Enable experimental inference skipping from QoS feedback"
                             "; Changeable while playing; disabling resets inference skipping",
                             false,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::QosAcceptedEventsDebug),
        g_param_spec_uint64("qos-accepted-events-debug",
                            "QoS accepted events debug",
                            "Debug-only count of QoS events committed by opkinfer",
                            0,
                            G_MAXUINT64,
                            0,
                            (GParamFlags)(G_PARAM_READABLE | G_PARAM_STATIC_STRINGS)));

    constexpr auto startupFlags = static_cast<GParamFlags>(
        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY);
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::AdaptiveEnabled),
        g_param_spec_boolean("adaptive-enabled",
                             "Adaptive video inference",
                             "Adjust inference cadence to sustain target-fps at the video sink"
                             ". Changeable while playing",
                             FALSE,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_PLAYING)));
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::TargetFps),
        g_param_spec_double("target-fps",
                            "Target video FPS",
                            "Positive throughput goal at the opksink input. Set in NULL or READY",
                            0.0,
                            G_MAXDOUBLE,
                            opk::AdaptiveInference::defaultTargetFps,
                            startupFlags));
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::MaxInferenceN),
        g_param_spec_uint("max-inference-n",
                          "Maximum automatic inference interval",
                          "Largest every-Nth-frame interval selected in adaptive mode"
                          ". Set in NULL or READY",
                          1,
                          G_MAXUINT,
                          opk::AdaptiveInference::defaultMaxN,
                          startupFlags));
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::ManualInferenceN),
        g_param_spec_uint(
            "manual-inference-n",
            "Manual inference interval",
            "Run on every Nth input frame in adaptive mode (0 restarts automatic cadence)"
            ". Changeable while playing",
            0,
            G_MAXUINT,
            0,
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_PLAYING)));
    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::CurrentInferenceN),
        g_param_spec_uint("current-inference-n",
                          "Current inference interval",
                          "Effective video inference stride, or 1 for audio or disabled adaptation",
                          1,
                          G_MAXUINT,
                          1,
                          static_cast<GParamFlags>(G_PARAM_READABLE | G_PARAM_STATIC_STRINGS)));

#if G_BYTE_ORDER == G_LITTLE_ENDIAN
#define OPKINFER_AUDIO_FORMATS "{U8,S16LE,S24LE,S32LE,F32LE}"
#else
#define OPKINFER_AUDIO_FORMATS "{U8,S16BE,S24LE,S32BE,F32BE}"
#endif
#define OPKINFER_AUDIO_CAPS                                                                        \
    "audio/x-raw, format=" OPKINFER_AUDIO_FORMATS                                                  \
    ", layout=interleaved, rate=[1,384000], channels=[1,64]"

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::AudioHopSamples),
        g_param_spec_uint(
            "audio-hop-samples",
            "Audio hop samples",
            "New mono 16 kHz samples between audio windows; 0 uses the PCM input window size"
            "; Set in NULL or READY; restart via READY required because audio window scheduling is "
            "configured during negotiation",
            0,
            G_MAXUINT,
            0,
            static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                     GST_PARAM_MUTABLE_READY)));

    g_object_class_install_property(
        objectClass,
        static_cast<guint>(PropertyId::CopyInput),
        g_param_spec_boolean("copy-input",
                             "Copy input",
                             "Copy video into CPU memory instead of retaining the input DMA-BUF"
                             "; Set in NULL or READY; restart via READY required because video "
                             "memory and caps are negotiated at startup",
                             FALSE,
                             static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                                      GST_PARAM_MUTABLE_READY)));

    GstCaps *const caps = gst_caps_from_string(
        (std::string(gst::Tools::supportedVideoCaps) + "; " OPKINFER_AUDIO_CAPS).c_str());
    gst_element_class_add_pad_template(
        elementClass, gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS, caps));
    gst_element_class_add_pad_template(
        elementClass, gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, caps));
    gst_caps_unref(caps);
#undef OPKINFER_AUDIO_CAPS
#undef OPKINFER_AUDIO_FORMATS

    gst_element_class_set_static_metadata(elementClass,
                                          "OPK Inference",
                                          "Filter/Effect/Video",
                                          "ONNX Runtime inference",
                                          "Arm Limited <perception-fdbck@arm.com>");

    baseTransformClass->start = gst_opkinfer_start;
    baseTransformClass->stop = gst_opkinfer_stop;
    baseTransformClass->set_caps = gst_opkinfer_set_caps;
    baseTransformClass->transform_caps = gst_opkinfer_transform_caps;
    baseTransformClass->sink_event = gst_opkinfer_sink_event;
    baseTransformClass->src_event = gst_opkinfer_src_event;
    baseTransformClass->transform_ip = gst_opkinfer_transform_ip;
    baseTransformClass->prepare_output_buffer = gst_opkinfer_prepare_output_buffer;
    elementClass->change_state = gst_opkinfer_change_state;
}

static void gst_opkinfer_init(GstOpkInfer *self) {
    self->opChainPath = nullptr;
    self->nextFrameId = 0;
    self->frameIdsExhausted = FALSE;
    self->active = true;
    self->autoActivateModelDependencies = true;
    self->copyInput = false;
    std::construct_at(&self->runtimeMembers);
    std::construct_at(&self->inputBindings);
    std::construct_at(&self->adaptive);
    std::construct_at(&self->region);
    self->inferId = nullptr;
    self->qosEnabled = false;
    self->qosAcceptedEventsDebug = 0;
    self->qosEarliestTime = GST_CLOCK_TIME_NONE;
    self->processingSkipFrames = 0;
    self->qosProportion = 1.0;
    self->qosTimestamp = GST_CLOCK_TIME_NONE;
    self->qosProcessed = 0;
    self->qosDropped = 0;
    self->qosGeneration = 0;

    gst_video_info_init(&self->videoInfo);
    gst_audio_info_init(&self->audioInfo);
    g_atomic_int_set(&self->isAudio, FALSE);
    self->audioHopSamples = 0;

    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_qos_enabled(GST_BASE_TRANSFORM(self), FALSE);
}

static gboolean opkinfer_plugin_init(GstPlugin *plugin) {
    return gst_element_register(plugin, "opkinfer", GST_RANK_NONE, GST_TYPE_OPKINFER);
}

GST_PLUGIN_DEFINE(GST_VERSION_MAJOR,
                  GST_VERSION_MINOR,
                  opkinfer,
                  "OPK inference (YOLO + ONNX Runtime)",
                  opkinfer_plugin_init,
                  "1.0",
                  "Apache 2.0",
                  "opk-elements",
                  "https://www.arm.com/")
