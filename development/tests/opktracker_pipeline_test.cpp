/*
 * SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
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

#include <gtest/gtest.h>

#include "gst/FrameResultsMeta.h"
#include "gst/ResultInvalidationEvent.h"
#include <algorithm>
#include <array>
#include <gst/base/gstbasetransform.h>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace open_perception_kit;
using namespace open_perception_kit::metadata;
using Meta = opk::FrameResultsMeta;
constexpr auto capsText = "video/x-raw,format=BGRA,width=100,height=100,framerate=10/1";

FrameResults observations(const bool empty = false, const char *const producerId = "detector") {
    FrameResults results;
    BoxDetectionsT boxes;
    const auto producer = makeProducerInfo(producerId, "fixture", "fixture");
    boxes.layer = makeLayerInfo({.producer = producer.get()});
    if (!empty) {
        auto detection = std::make_unique<BoxDetectionT>();
        detection->object = makeObjectMeta(42);
        detection->box = makeImageBoundingBox(
            {.width = 100, .height = 100, .frameId = 1, .frameWidth = 100, .frameHeight = 100},
            10,
            20,
            30,
            40);
        detection->confidence = .9f;
        detection->text = "unchanged";
        boxes.detections.push_back(std::move(detection));
    }
    results.add(std::move(boxes));
    return results;
}

void addFilterDecision(
    FrameResults &results,
    const std::string &producer,
    const std::string &source,
    const std::string &type = opk::outputCapability<BoxDetectionsT>().payloadType) {
    FilteredDetectionsT decision;
    const auto identity = makeProducerInfo(producer, "fixture", "filter");
    decision.layer = makeLayerInfo({.producer = identity.get()});
    decision.source_producer = source;
    decision.source_payload_type = type;
    decision.filtered_object_ids = {42};
    results.add(std::move(decision));
}

template <class T> T payload(const FrameResults &results, const std::string &producer = "t/t") {
    T selected;
    size_t count = 0;
    results.for_each<T>([&](const auto &value) {
        if (value.layer && value.layer->producer &&
            value.layer->producer->instance_id == producer) {
            selected = value;
            ++count;
        }
    });
    EXPECT_EQ(count, 1U);
    return selected;
}

// Real linked element pads, without an opkinfer or an asynchronous source thread.
// Buffers traverse GstBaseTransform negotiation and prepare_output_buffer normally.
class TrackerPipelineTest : public testing::Test {
  protected:
    GstElement *chain = nullptr;
    GstElement *tracker = nullptr;
    GstPad *source = nullptr;
    GstPad *sink = nullptr;
    GstBuffer *output = nullptr;
    GstBus *bus = nullptr;
    std::vector<std::string> order;
    std::vector<opk::OutputReference> invalidated;
    unsigned int frame = 0;

    void SetUp() override {
        gst_init(nullptr, nullptr);
        g_autoptr(GstPlugin) plugin = gst_plugin_load_file(OPK_TRACKER_PATH, nullptr);
        ASSERT_NE(plugin, nullptr);
    }

    void start(const std::string &extra = "", const char *const inputs = "[\"detector\"]") {
        const auto description =
            "opktracker name=t min-hits-to-confirm=1 input-producers=" + std::string(inputs) +
            extra;
        chain = gst_parse_bin_from_description(description.c_str(), TRUE, nullptr);
        ASSERT_NE(chain, nullptr);
        tracker = gst_bin_get_by_name(GST_BIN(chain), "t");
        ASSERT_NE(tracker, nullptr);
        bus = gst_bus_new();
        gst_element_set_bus(chain, bus);
        source = gst_pad_new("source", GST_PAD_SRC);
        static GstStaticPadTemplate sinkTemplate =
            GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
        sink = gst_pad_new_from_static_template(&sinkTemplate, "sink");
        gst_pad_set_element_private(sink, this);
        gst_pad_set_chain_function(sink, [](GstPad *pad, GstObject *, GstBuffer *buffer) {
            auto &self = *static_cast<TrackerPipelineTest *>(gst_pad_get_element_private(pad));
            gst_clear_buffer(&self.output);
            self.output = buffer;
            self.order.emplace_back("buffer");
            return GST_FLOW_OK;
        });
        gst_pad_set_event_function(sink, [](GstPad *pad, GstObject *, GstEvent *event) -> gboolean {
            auto &self = *static_cast<TrackerPipelineTest *>(gst_pad_get_element_private(pad));
            self.order.emplace_back(GST_EVENT_TYPE_NAME(event));
            if (opk::result_invalidation_event::matches(event))
                for (const auto &address : opk::result_requirement_event::readOutputs(
                         gst_event_get_structure(event), "outputs"))
                    opk::result_invalidation_event::append(self.invalidated, address);
            gst_event_unref(event);
            return TRUE;
        });
        ASSERT_TRUE(gst_pad_set_active(source, TRUE));
        ASSERT_TRUE(gst_pad_set_active(sink, TRUE));
        g_autoptr(GstPad) input = gst_element_get_static_pad(chain, "sink");
        g_autoptr(GstPad) result = gst_element_get_static_pad(chain, "src");
        ASSERT_EQ(gst_pad_link(source, input), GST_PAD_LINK_OK);
        ASSERT_EQ(gst_pad_link(result, sink), GST_PAD_LINK_OK);
        ASSERT_NE(gst_element_set_state(chain, GST_STATE_PLAYING), GST_STATE_CHANGE_FAILURE);
        ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_stream_start("standalone")));
        g_autoptr(GstCaps) caps = gst_caps_from_string(capsText);
        ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_caps(caps)));
        segment();
    }

    void segment() {
        GstSegment value;
        gst_segment_init(&value, GST_FORMAT_TIME);
        ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_segment(&value)));
    }

    std::shared_ptr<const FrameResults> push(const FrameResults *const results = nullptr,
                                             const bool timestamp = true,
                                             const bool discontinuity = false) {
        auto *const buffer = gst_buffer_new_allocate(nullptr, 40000, nullptr);
        gst_buffer_memset(buffer, 0, 19, 40000);
        GST_BUFFER_PTS(buffer) =
            timestamp ? GstClockTime{frame} * 100 * GST_MSECOND : GST_CLOCK_TIME_NONE;
        GST_BUFFER_DURATION(buffer) = 100 * GST_MSECOND;
        if (discontinuity)
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
        ++frame;
        if (results) {
            EXPECT_NE(Meta::add(buffer, *results), nullptr);
        }
        // Force the real writable-header path; pixels and original metadata must stay shared/COW.
        g_autoptr(GstBuffer) original = gst_buffer_ref(buffer);
        const auto before = Meta::read(original);
        gst_clear_buffer(&output);
        EXPECT_EQ(gst_pad_push(source, buffer), GST_FLOW_OK);
        if (!output)
            return std::make_shared<FrameResults>();
        EXPECT_NE(output, original);
        EXPECT_EQ(gst_buffer_peek_memory(output, 0), gst_buffer_peek_memory(original, 0));
        EXPECT_EQ(GST_BUFFER_PTS(output), GST_BUFFER_PTS(original));
        EXPECT_EQ(Meta::read(original), before);
        EXPECT_EQ(gst_buffer_get_n_meta(output, Meta::api_type()), 1U);
        EXPECT_TRUE(Meta::has(output));
        return Meta::read(output);
    }

    void TearDown() override {
        std::array<GWeakRef, 3> released;
        g_weak_ref_init(&released[0], chain);
        g_weak_ref_init(&released[1], tracker);
        g_weak_ref_init(&released[2], bus);
        if (chain)
            gst_element_set_state(chain, GST_STATE_NULL);
        // Unlike GstPipeline, this bare bin does not flush messages holding source references.
        if (bus)
            gst_bus_set_flushing(bus, TRUE);
        if (source)
            gst_pad_set_active(source, FALSE);
        if (sink)
            gst_pad_set_active(sink, FALSE);
        gst_clear_buffer(&output);
        gst_clear_object(&source);
        gst_clear_object(&sink);
        gst_clear_object(&tracker);
        gst_clear_object(&chain);
        gst_clear_object(&bus);
        for (auto &reference : released) {
            g_autoptr(GObject) retained = static_cast<GObject *>(g_weak_ref_get(&reference));
            EXPECT_EQ(retained, nullptr) << "Fixture object retained after teardown";
            g_weak_ref_clear(&reference);
        }
    }
};

TEST_F(TrackerPipelineTest, MetadataFreeFreshAndUnconnectedEmitEmptyRoots) {
    start("", "[]");
    const auto fresh = push();
    EXPECT_TRUE(payload<ObjectTracksT>(*fresh).tracks.empty());
    EXPECT_TRUE(payload<TrackTracesT>(*fresh).traces.empty());
    const auto boxes = observations();
    const auto unconnected = push(&boxes);
    EXPECT_TRUE(payload<ObjectTracksT>(*unconnected).tracks.empty());
    EXPECT_TRUE(payload<TrackTracesT>(*unconnected).traces.empty());
    EXPECT_EQ(unconnected->count<BoxDetectionsT>(), 1U);
}

TEST_F(TrackerPipelineTest, FilterInvalidationWaitsForTypedProvenanceThenResetsBeforeBuffer) {
    start();
    const auto boxes = observations();
    const auto initial = payload<ObjectTracksT>(*push(&boxes));
    ASSERT_EQ(initial.tracks.size(), 1U);
    const auto session = initial.tracks[0]->identity->session_id;
    const opk::OutputReference filter{opk::outputCapability<FilteredDetectionsT>().payloadType,
                                      "middle/filter"};
    invalidated.clear();
    ASSERT_TRUE(opk::result_invalidation_event::publish(source, {filter}));
    EXPECT_EQ(invalidated, std::vector{filter}); // No guessed source association.
    EXPECT_EQ(payload<ObjectTracksT>(*push(&boxes)).tracks[0]->identity->session_id, session);

    FrameResults unrelated;
    addFilterDecision(unrelated, filter.producerId, "other");
    const auto predicted = payload<ObjectTracksT>(*push(&unrelated));
    ASSERT_EQ(predicted.tracks.size(), 1U);
    EXPECT_EQ(predicted.tracks[0]->identity->session_id, session);
    EXPECT_EQ(predicted.tracks[0]->sample->state, TrackObservationState::Predicted);

    auto excluded = observations();
    addFilterDecision(excluded, filter.producerId, "detector");
    order.clear();
    invalidated.clear();
    const auto changed = push(&excluded);
    EXPECT_TRUE(payload<ObjectTracksT>(*changed).tracks.empty());
    EXPECT_EQ(changed->count<BoxDetectionsT>(), 1U);
    EXPECT_EQ(invalidated,
              (std::vector<opk::OutputReference>{
                  {opk::outputCapability<ObjectTracksT>().payloadType, "t/t"},
                  {opk::outputCapability<TrackTracesT>().payloadType, "t/t"}}));
    ASSERT_GE(order.size(), 3U);
    EXPECT_EQ(order[order.size() - 2], "custom-downstream-sticky");
    EXPECT_EQ(order.back(), "buffer");

    const auto reseeded = payload<ObjectTracksT>(*push(&boxes));
    ASSERT_EQ(reseeded.tracks.size(), 1U);
    EXPECT_NE(reseeded.tracks[0]->identity->session_id, session);
    invalidated.clear();
    ASSERT_TRUE(opk::result_invalidation_event::publish(source, {filter}));
    EXPECT_EQ(invalidated.size(), 3U); // Known filter still matters when it later keeps all.
    EXPECT_TRUE(payload<ObjectTracksT>(*push()).tracks.empty());
}

TEST_F(TrackerPipelineTest, UnrelatedFilterSourcesAndPayloadTypesPreserveHistory) {
    start();
    const auto boxes = observations();
    const auto seeded = payload<ObjectTracksT>(*push(&boxes));
    ASSERT_EQ(seeded.tracks.size(), 1U);
    for (const bool otherType : {false, true}) {
        const opk::OutputReference filter{opk::outputCapability<FilteredDetectionsT>().payloadType,
                                          otherType ? "other-type/filter" : "other-source/filter"};
        invalidated.clear();
        ASSERT_TRUE(opk::result_invalidation_event::publish(source, {filter}));
        FrameResults unrelated;
        addFilterDecision(unrelated,
                          filter.producerId,
                          otherType ? "detector" : "other",
                          otherType ? opk::outputCapability<ObjectTracksT>().payloadType
                                    : opk::outputCapability<BoxDetectionsT>().payloadType);
        const auto predicted = payload<ObjectTracksT>(*push(&unrelated));
        ASSERT_EQ(predicted.tracks.size(), 1U);
        EXPECT_EQ(predicted.tracks[0]->identity->session_id,
                  seeded.tracks[0]->identity->session_id);
        EXPECT_EQ(invalidated, std::vector{filter});
    }
}

TEST_F(TrackerPipelineTest, FilterDependencyCapacityFailsWithoutForwardingBuffer) {
    start();
    FrameResults results;
    for (size_t index = 0; index < 4097; ++index)
        addFilterDecision(results, "filter-" + std::to_string(index), "detector");
    auto *const buffer = gst_buffer_new_allocate(nullptr, 40000, nullptr);
    ASSERT_NE(Meta::add(buffer, results), nullptr);
    EXPECT_EQ(gst_pad_push(source, buffer), GST_FLOW_ERROR);
    EXPECT_EQ(output, nullptr);
    g_autoptr(GstMessage) error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    ASSERT_NE(error, nullptr);
}

TEST_F(TrackerPipelineTest, StartupUnknownFilterDoesNotResetLaterHealthyHistory) {
    start();
    const opk::OutputReference filter{opk::outputCapability<FilteredDetectionsT>().payloadType,
                                      "middle/filter"};
    ASSERT_TRUE(opk::result_invalidation_event::publish(source, {filter}));
    const auto boxes = observations();
    const auto seeded = payload<ObjectTracksT>(*push(&boxes));
    auto excluded = observations();
    addFilterDecision(excluded, filter.producerId, "detector");
    const auto predicted = payload<ObjectTracksT>(*push(&excluded));
    ASSERT_EQ(predicted.tracks.size(), 1U);
    EXPECT_EQ(predicted.tracks[0]->identity->session_id, seeded.tracks[0]->identity->session_id);
    EXPECT_EQ(predicted.tracks[0]->identity->track_id, seeded.tracks[0]->identity->track_id);
}

TEST_F(TrackerPipelineTest, SerializedFilterRebindRetiresOldSourceDependency) {
    start();
    const auto boxes = observations();
    const auto type = opk::outputCapability<BoxDetectionsT>().payloadType;
    const opk::OutputReference filter{opk::outputCapability<FilteredDetectionsT>().payloadType,
                                      "middle/filter"};
    ASSERT_TRUE(opk::result_invalidation_event::publish(
        source, {filter}, {{filter.producerId, {{type, "detector"}}}}));
    const auto before = payload<ObjectTracksT>(*push(&boxes));
    const opk::FilterSourceMap rebound{{filter.producerId, {{type, "other"}}}};
    ASSERT_TRUE(opk::result_invalidation_event::publish(source, {filter}, rebound));
    const auto after = payload<ObjectTracksT>(*push(&boxes));
    EXPECT_NE(after.tracks[0]->identity->session_id, before.tracks[0]->identity->session_id);
    ASSERT_TRUE(opk::result_invalidation_event::publish(source, {filter}, rebound));
    EXPECT_EQ(payload<ObjectTracksT>(*push(&boxes)).tracks[0]->identity->session_id,
              after.tracks[0]->identity->session_id);
}

TEST_F(TrackerPipelineTest, PadLocalSlotsDoNotOverwriteExpandedAddresses) {
    start();
    const auto type = opk::outputCapability<BoxDetectionsT>().payloadType;
    ASSERT_TRUE(opk::result_invalidation_event::publish(source, {{type, "detector"}}));
    ASSERT_TRUE(opk::result_invalidation_event::publish(source, {{type, "unrelated"}}));
    g_autoptr(GstPad) outputPad = gst_element_get_static_pad(tracker, "src");
    std::vector<opk::OutputReference> retained;
    gst_pad_sticky_events_foreach(
        outputPad,
        [](GstPad *, GstEvent **event, gpointer data) -> gboolean {
            if (opk::result_invalidation_event::matches(*event))
                for (const auto &address : opk::result_requirement_event::readOutputs(
                         gst_event_get_structure(*event), "outputs"))
                    opk::result_invalidation_event::append(
                        *static_cast<std::vector<opk::OutputReference> *>(data), address);
            return TRUE;
        },
        &retained);
    EXPECT_EQ(retained.size(), 4U); // Two source addresses plus this tracker's tracks/traces.
}

TEST(InvalidationSlots, StructureNamesAreReusedAcrossProducerAndPadLifetimes) {
    gst_init(nullptr, nullptr);
    std::set<GQuark> names;
    for (unsigned index = 0; index < 32; ++index) {
        g_autoptr(GstPad) source = gst_pad_new(nullptr, GST_PAD_SRC);
        g_autoptr(GstPad) sink = gst_pad_new(nullptr, GST_PAD_SINK);
        gst_pad_set_event_function(sink, [](GstPad *, GstObject *, GstEvent *event) -> gboolean {
            gst_event_unref(event);
            return TRUE;
        });
        ASSERT_TRUE(gst_pad_set_active(source, TRUE));
        ASSERT_TRUE(gst_pad_set_active(sink, TRUE));
        ASSERT_EQ(gst_pad_link(source, sink), GST_PAD_LINK_OK);
        ASSERT_TRUE(opk::result_invalidation_event::publish(
            source,
            {{opk::outputCapability<BoxDetectionsT>().payloadType,
              "producer-" + std::to_string(index)}}));
        gst_pad_sticky_events_foreach(
            source,
            [](GstPad *, GstEvent **event, gpointer data) -> gboolean {
                if (opk::result_invalidation_event::matches(*event))
                    static_cast<std::set<GQuark> *>(data)->insert(
                        gst_structure_get_name_id(gst_event_get_structure(*event)));
                return TRUE;
            },
            &names);
        gst_pad_set_active(source, FALSE);
        gst_pad_set_active(sink, FALSE);
        gst_pad_unlink(source, sink);
    }
    EXPECT_EQ(names.size(), 1U);
}

TEST_F(TrackerPipelineTest, AllMetadataKindsHaveIdenticalPredictionTimingTracesAndExpiry) {
    start(" ! opktracker name=other min-hits-to-confirm=1 input-producers=[\"detector\"]");
    FrameResults roi;
    roi.add(InferenceRegionT{});
    FrameResults performance;
    performance.add(PerformanceMeasurementsT{});
    const auto unrelated = observations(false, "unselected");
    const auto empty = observations(true);
    const auto boxes = observations();
    std::vector<std::vector<double>> baseline;
    for (const auto *const gap :
         std::vector<const FrameResults *>{nullptr, &roi, &performance, &unrelated, &empty}) {
        // A local stream restart creates an independent, comparable sequence.
        ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_stream_start("sequence")));
        segment();
        frame = 0;
        EXPECT_TRUE(payload<ObjectTracksT>(*push()).tracks.empty());
        const auto seeded = push(&boxes);
        const auto seed = payload<ObjectTracksT>(*seeded);
        ASSERT_EQ(seed.tracks.size(), 1U);
        EXPECT_EQ(seed.tracks[0]->sample->frame_index, 2U);
        const auto session = seed.tracks[0]->identity->session_id;
        std::vector<std::vector<double>> sequence;
        for (unsigned int miss = 1; miss <= 6; ++miss) {
            const auto result = push(gap);
            const auto tracks = payload<ObjectTracksT>(*result);
            const auto other = payload<ObjectTracksT>(*result, "other/other");
            const auto traces = payload<TrackTracesT>(*result);
            EXPECT_EQ(tracks.tracks.size(), miss <= 5 ? 1U : 0U);
            EXPECT_EQ(other.tracks.size(), tracks.tracks.size());
            EXPECT_EQ(result->count<BoxDetectionsT>(),
                      gap == &unrelated || gap == &empty ? 1U : 0U);
            EXPECT_EQ(result->size(), (gap ? gap->size() : 0U) + 4U);
            if (miss == 6) {
                EXPECT_TRUE(traces.traces.empty());
                continue;
            }
            ASSERT_EQ(tracks.tracks.size(), 1U);
            const auto &track = *tracks.tracks[0];
            EXPECT_EQ(track.identity->session_id, session);
            EXPECT_EQ(track.sample->frame_index, miss + 2U);
            EXPECT_EQ(track.sample->state, TrackObservationState::Predicted);
            EXPECT_EQ(track.sample->time_source, TrackingTimeSource::MediaDelta);
            EXPECT_EQ(track.source_frame_index, 2U);
            EXPECT_EQ(track.source_id, 42U);
            EXPECT_FALSE(track.association);
            EXPECT_EQ(track.text, "unchanged");
            EXPECT_EQ(track.sample->frame_index, other.tracks[0]->sample->frame_index);
            EXPECT_EQ(track.sample->elapsed_ms, other.tracks[0]->sample->elapsed_ms);
            ASSERT_EQ(traces.traces.size(), 1U);
            EXPECT_EQ(traces.traces[0]->points.size(), miss + 1U);
            std::vector<double> semantics{track.box->x,
                                          track.box->y,
                                          track.box->width,
                                          track.box->height,
                                          track.sample->elapsed_ms};
            for (const auto &point : traces.traces[0]->points) {
                semantics.push_back(point->x);
                semantics.push_back(point->y);
                semantics.push_back(point->sample->frame_index);
                semantics.push_back(point->sample->elapsed_ms);
                semantics.push_back(static_cast<double>(point->sample->state));
                semantics.push_back(static_cast<double>(point->sample->time_source));
            }
            sequence.push_back(std::move(semantics));
        }
        if (!gap)
            baseline = sequence;
        else
            EXPECT_EQ(sequence, baseline);
        const auto reseeded = payload<ObjectTracksT>(*push(&boxes));
        ASSERT_EQ(reseeded.tracks.size(), 1U);
        EXPECT_EQ(reseeded.tracks[0]->identity->track_id, 2U);
        EXPECT_EQ(reseeded.tracks[0]->sample->frame_index, 9U);
    }
}

TEST_F(TrackerPipelineTest, OutputFlagsDoNotStopAgingAndMissingTimeUsesFallback) {
    start(" emit-predicted-detections=false emit-trace=false max-missed-frames=1 "
          "kalman-dt-fallback=0.1");
    const auto boxes = observations();
    const auto seeded = payload<ObjectTracksT>(*push(&boxes, false));
    ASSERT_EQ(seeded.tracks.size(), 1U);
    for (int i = 0; i < 2; ++i) {
        const auto gap = push(nullptr, false);
        EXPECT_TRUE(payload<ObjectTracksT>(*gap).tracks.empty());
        EXPECT_EQ(gap->count<TrackTracesT>(), 0U);
    }
    const auto reseeded = payload<ObjectTracksT>(*push(&boxes, false));
    ASSERT_EQ(reseeded.tracks.size(), 1U);
    EXPECT_EQ(reseeded.tracks[0]->identity->track_id, 2U);
    EXPECT_EQ(reseeded.tracks[0]->sample->frame_index, 4U);
    EXPECT_EQ(reseeded.tracks[0]->sample->time_source, TrackingTimeSource::FallbackDelta);
    EXPECT_NEAR(
        reseeded.tracks[0]->sample->elapsed_ms - seeded.tracks[0]->sample->elapsed_ms, 300, .001);
}

TEST_F(TrackerPipelineTest, LocalStreamFlushAndCapsResetBeforeNextBufferOnly) {
    start();
    const auto boxes = observations();
    auto seeded = payload<ObjectTracksT>(*push(&boxes));
    ASSERT_EQ(seeded.tracks.size(), 1U);
    EXPECT_EQ(seeded.tracks[0]->sample->frame_index, 1U);
    for (const auto *const changed :
         {"stream", "flush", "dimensions", "par", "colorimetry", "top", "bottom"}) {
        SCOPED_TRACE(changed);
        const auto previous = seeded.tracks[0]->identity->session_id;
        order.clear();
        invalidated.clear();
        if (std::string(changed) == "stream") {
            ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_stream_start("next")));
            segment();
        } else if (std::string(changed) == "flush") {
            ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_flush_start()));
            ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_flush_stop(FALSE)));
            segment();
        } else {
            auto text =
                std::string(capsText) + ",width=80" +
                (std::string(changed) == "dimensions" ? ""
                 : std::string(changed) == "par" ? ",pixel-aspect-ratio=4/3"
                                                 : ",pixel-aspect-ratio=4/3,colorimetry=bt709");
            if (std::string(changed) == "top" || std::string(changed) == "bottom")
                text += std::string(",interlace-mode=interleaved,field-order=") +
                        (std::string(changed) == "top" ? "top-field-first" : "bottom-field-first");
            g_autoptr(GstCaps) caps = gst_caps_from_string(text.c_str());
            ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_caps(caps)));
        }
        EXPECT_TRUE(invalidated.empty()); // No custom event from native event/caps callbacks.
        EXPECT_TRUE(payload<ObjectTracksT>(*push()).tracks.empty());
        ASSERT_GE(order.size(), 2U);
        EXPECT_EQ(order[order.size() - 2], "custom-downstream-sticky");
        EXPECT_EQ(order.back(), "buffer");
        ASSERT_EQ(invalidated.size(), 2U);
        for (const auto &address : invalidated)
            EXPECT_EQ(address.producerId, "t/t");
        seeded = payload<ObjectTracksT>(*push(&boxes));
        ASSERT_EQ(seeded.tracks.size(), 1U);
        EXPECT_NE(seeded.tracks[0]->identity->session_id, previous);
        EXPECT_EQ(seeded.tracks[0]->sample->frame_index, 2U);
    }
}

TEST_F(TrackerPipelineTest, EquivalentInvalidCapsAndOrdinaryDiscontinuitiesPreserveHistory) {
    start();
    const auto boxes = observations();
    const auto seeded = payload<ObjectTracksT>(*push(&boxes));
    ASSERT_EQ(seeded.tracks.size(), 1U);
    g_autoptr(GstCaps) caps = gst_caps_from_string(capsText);
    ASSERT_TRUE(gst_pad_push_event(source, gst_event_new_caps(caps)));
    auto *const base = GST_BASE_TRANSFORM(tracker);
    auto *const klass = GST_BASE_TRANSFORM_GET_CLASS(base);
    g_autoptr(GstCaps) invalid =
        gst_caps_from_string("video/x-raw,format=GRAY8,width=80,height=80");
    EXPECT_FALSE(klass->set_caps(base, invalid, invalid));
    // Calling the accepted caps callback again catches accidental installation of rejected info.
    EXPECT_TRUE(klass->set_caps(base, caps, caps));
    order.clear();
    segment();
    ASSERT_TRUE(
        gst_pad_push_event(source, gst_event_new_gap(100 * GST_MSECOND, 100 * GST_MSECOND)));
    const auto predicted = payload<ObjectTracksT>(*push(nullptr, true, true));
    ASSERT_EQ(predicted.tracks.size(), 1U);
    EXPECT_EQ(predicted.tracks[0]->identity->session_id, seeded.tracks[0]->identity->session_id);
    EXPECT_EQ(predicted.tracks[0]->sample->frame_index, 2U);
    EXPECT_EQ(predicted.tracks[0]->sample->state, TrackObservationState::Predicted);
    EXPECT_EQ(std::ranges::count(order, "custom-downstream-sticky"), 0);
}

TEST_F(TrackerPipelineTest,
       DeepFlushRetainsBothAddressesBeforeAnyBufferWithoutReplayingDeliveredOnes) {
    start(" ! identity name=forward");
    push();
    gst_clear_buffer(&output);
    order.clear();
    invalidated.clear();
    g_autoptr(GstPad) producer = gst_element_get_static_pad(tracker, "src");
    g_autoptr(GstPad) peer = gst_pad_get_peer(producer);
    ASSERT_TRUE(gst_pad_send_event(sink, gst_event_new_flush_start()));
    EXPECT_FALSE(GST_PAD_IS_FLUSHING(producer));
    EXPECT_FALSE(GST_PAD_IS_FLUSHING(peer));
    const opk::OutputReference first{opk::outputCapability<BoxDetectionsT>().payloadType, "first"};
    const opk::OutputReference second{opk::outputCapability<ObjectEmbeddingsT>().payloadType,
                                      "second"};
    std::vector<opk::OutputReference> pending{first};
    ASSERT_TRUE(opk::result_invalidation_event::publish(producer, pending));
    // No intervening buffer: last flow is still OK even though A is undelivered.
    EXPECT_EQ(gst_pad_get_last_flow_return(producer), GST_FLOW_OK);
    EXPECT_EQ(output, nullptr);
    EXPECT_TRUE(invalidated.empty());
    pending = {second};
    ASSERT_TRUE(opk::result_invalidation_event::publish(producer, pending));
    ASSERT_TRUE(gst_pad_send_event(sink, gst_event_new_flush_stop(FALSE)));
    segment();
    EXPECT_EQ(gst_pad_push(producer, gst_buffer_new_allocate(nullptr, 40000, nullptr)),
              GST_FLOW_OK);
    ASSERT_NE(output, nullptr);
    ASSERT_EQ(invalidated.size(), 2U);
    EXPECT_NE(std::ranges::find(invalidated, first), invalidated.end());
    EXPECT_NE(std::ranges::find(invalidated, second), invalidated.end());
    ASSERT_GE(order.size(), 2U);
    EXPECT_EQ(order[order.size() - 2], "custom-downstream-sticky");
    EXPECT_EQ(order.back(), "buffer");
    invalidated.clear();
    ASSERT_TRUE(opk::result_invalidation_event::publish(producer, pending));
    EXPECT_EQ(gst_pad_push(producer, gst_buffer_new_allocate(nullptr, 40000, nullptr)),
              GST_FLOW_OK);
    EXPECT_EQ(invalidated, pending); // Delivered A must not reset its consumer again on B.
    order.clear();
    std::vector<opk::OutputReference> oversized;
    oversized.reserve(4097);
    for (size_t index = 0; index < 4097; ++index)
        oversized.push_back({first.payloadType, "slot-" + std::to_string(index)});
    EXPECT_FALSE(opk::result_invalidation_event::publish(producer, oversized));
    EXPECT_TRUE(order.empty()); // Capacity failure must not publish a partial replacement.
}

TEST_F(TrackerPipelineTest, MetadataMutationFailureIsAnElementErrorNotSuccess) {
    start();
    push(); // Deliver the initial local invalidation first.
    g_autoptr(GstBuffer) broken = gst_buffer_new();
    // Native GstMeta init without the wrapper's payload attachment models missing payload storage.
    ASSERT_NE(gst_buffer_add_meta(broken, Meta::info(), nullptr), nullptr);
    auto *const base = GST_BASE_TRANSFORM(tracker);
    EXPECT_EQ(GST_BASE_TRANSFORM_GET_CLASS(base)->transform_ip(base, broken), GST_FLOW_ERROR);
    g_autoptr(GstMessage) error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    ASSERT_NE(error, nullptr);
}

TEST_F(TrackerPipelineTest, ProcessingExceptionStopsTheBufferWithoutForwardingIt) {
    start();
    push();
    order.clear();
    gst_clear_buffer(&output);
    auto *const broken = gst_buffer_new_allocate(nullptr, 40000, nullptr);
    ASSERT_NE(Meta::add(broken, FrameResults(std::span<const uint8_t>{})), nullptr);
    // Publishing to an invalid envelope throws from the SDK after tracking has begun.
    EXPECT_EQ(gst_pad_push(source, broken), GST_FLOW_ERROR);
    EXPECT_EQ(output, nullptr);
    EXPECT_TRUE(order.empty());
    g_autoptr(GstMessage) message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    ASSERT_NE(message, nullptr);
    g_autoptr(GError) error = nullptr;
    gst_message_parse_error(message, &error, nullptr);
    EXPECT_NE(std::string(error->message).find("Failed to process buffer:"), std::string::npos);
}

} // namespace
