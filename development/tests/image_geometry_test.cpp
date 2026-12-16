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

#include "FrameInputs.h"
#include "InferenceControllerOp.h"
#include "mediaio/PixelBufferVideoFrame.h"
#include "opk/FrameResults.h"
#include "opk/InferenceRegion.h"
#include "postproc/ScrfdParser.h"
#include "postproc/UltrafaceParser.h"
#include "tracking_test_helpers.h"
#include <cmath>
#include <cstddef>
#include <gtest/gtest.h>
#include <limits>

namespace {
const opk::ImageInferenceMetadata Crop{.width = 200,
                                       .height = 100,
                                       .frameId = 42,
                                       .frameWidth = 640,
                                       .frameHeight = 480,
                                       .cropX = 100,
                                       .cropY = 50};
}

TEST(ImageGeometry, NormalizedAndPixelCropsProjectIdenticallyAfterResize) {
    const auto normalized =
        open_perception_kit::makeImageBoundingBox(Crop, .25f, .5f, .5f, .25f, true);
    const auto pixels = open_perception_kit::makeImageBoundingBox(Crop, 50, 50, 100, 25);
    const auto first = open_perception_kit::projectBoundingBox(*normalized, 1280, 960);
    const auto second = open_perception_kit::projectBoundingBox(*pixels, 1280, 960);
    const std::array<double, 4> expected{300, 200, 200, 50};
    EXPECT_EQ(first, std::make_optional(expected));
    EXPECT_EQ(second, std::make_optional(expected));
}

TEST(InferenceRegion, StrictNormalizedContractAndEndpointRounding) {
    const auto roi = opk::InferenceRegion::parse(R"({"x":0.25,"y":0.25,"width":0.5,"height":0.5})");
    ASSERT_TRUE(roi);
    const auto pixels = roi->resolve(641, 479);
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels->x, 160U);
    EXPECT_EQ(pixels->y, 120U);
    EXPECT_EQ(pixels->width, 321U);
    EXPECT_EQ(pixels->height, 239U);
    EXPECT_TRUE(roi->explicitlyConfigured);
    const auto explicitNormalized = opk::InferenceRegion::parse(
        R"({"x":0.25,"y":0.25,"width":0.5,"height":0.5,"units":"normalized"})");
    ASSERT_TRUE(explicitNormalized);
    EXPECT_TRUE(explicitNormalized->sameGeometry(*roi));
    EXPECT_EQ(explicitNormalized->json(), roi->json());
    EXPECT_EQ(nlohmann::json::parse(explicitNormalized->json()).size(), 4U);
    EXPECT_TRUE(opk::InferenceRegion::parse(roi->json().c_str())->sameGeometry(*roi));
    EXPECT_FALSE(opk::InferenceRegion::parse(nullptr)->explicitlyConfigured);
    EXPECT_FALSE(opk::InferenceRegion::parse("null")->explicitlyConfigured);
    for (const auto *const invalid : {"",
                                      "[]",
                                      "false",
                                      "{}",
                                      R"({"x":0,"x":0,"y":0,"width":1,"height":1})",
                                      R"({"x":0,"y":0,"width":1,"height":1,"extra":0})",
                                      R"({"x":0,"y":0,"width":true,"height":1})",
                                      R"({"x":0,"y":0,"width":1,"height":true})",
                                      R"({"x":0,"y":0,"width":0,"height":0.5})",
                                      R"({"x":0,"y":0,"width":0.5,"height":0})",
                                      R"({"x":0,"y":0,"width":-0.1,"height":0.5})",
                                      R"({"x":0,"y":0,"width":0.5,"height":-0.1})",
                                      R"({"x":-0.1,"y":0,"width":0.5,"height":0.5})",
                                      R"({"x":0.6,"y":0,"width":0.5,"height":0.25})",
                                      R"({"x":0,"y":0.8,"width":0.2,"height":0.3})",
                                      R"({"x":0,"y":0,"width":1.1,"height":0.25})",
                                      R"({"x":0,"y":0,"width":0.25,"height":1.1})",
                                      R"({"x":0,"y":0,"width":1e400,"height":1})",
                                      R"({"x":0,"y":0,"width":1,"height":1e400})"})
        EXPECT_FALSE(opk::InferenceRegion::parse(invalid)) << invalid;
    const auto roundoff =
        opk::InferenceRegion::parse(R"({"x":0,"y":0,"width":0.5,"height":0.5000000000000001})");
    ASSERT_TRUE(roundoff);
    const auto readback = opk::InferenceRegion::parse(roundoff->json().c_str());
    ASSERT_TRUE(readback);
    EXPECT_EQ(readback->width, .5);
    EXPECT_EQ(readback->height, .5000000000000001);
    for (const auto *const selection : {R"({"x":0,"y":0,"width":0.0001,"height":0.5})",
                                        R"({"x":0,"y":0,"width":0.5,"height":0.0001})"}) {
        const auto tiny = opk::InferenceRegion::parse(selection);
        ASSERT_TRUE(tiny);
        EXPECT_FALSE(tiny->resolve(1, 1));
    }
    EXPECT_FALSE(roi->resolve(0, 480));
    EXPECT_FALSE(roi->resolve(640, 0));
    EXPECT_FALSE(opk::InferenceRegion::parse(std::string(4097, ' ').c_str()));
    EXPECT_TRUE(opk::InferenceRegion{}.resolve(1, 1));
}

TEST(InferenceRegion, PixelCoordinatesRemainIntegralBoundedAndFixedAcrossFrameSizes) {
    const auto roi = opk::InferenceRegion::parse(
        R"({"x":80.0,"y":60,"width":160,"height":120.0,"units":"pixels"})");
    ASSERT_TRUE(roi);
    EXPECT_TRUE(roi->explicitlyConfigured);
    EXPECT_EQ(roi->json(), R"({"height":120,"units":"pixels","width":160,"x":80,"y":60})");
    const auto readback = opk::InferenceRegion::parse(roi->json().c_str());
    ASSERT_TRUE(readback);
    EXPECT_TRUE(readback->sameGeometry(*roi));
    const auto normalized =
        opk::InferenceRegion::parse(R"({"x":0.25,"y":0.25,"width":0.5,"height":0.5})");
    ASSERT_TRUE(normalized);
    EXPECT_FALSE(roi->sameGeometry(*normalized));
    for (const auto scale : {1U, 2U}) {
        const auto pixels = roi->resolve(320 * scale, 240 * scale);
        const auto fractions = normalized->resolve(320 * scale, 240 * scale);
        ASSERT_TRUE(pixels);
        ASSERT_TRUE(fractions);
        EXPECT_EQ(pixels->x, 80U);
        EXPECT_EQ(pixels->y, 60U);
        EXPECT_EQ(pixels->width, 160U);
        EXPECT_EQ(pixels->height, 120U);
        EXPECT_EQ(fractions->x, pixels->x * scale);
        EXPECT_EQ(fractions->y, pixels->y * scale);
        EXPECT_EQ(fractions->width, pixels->width * scale);
        EXPECT_EQ(fractions->height, pixels->height * scale);
    }
    EXPECT_TRUE(roi->resolve(240, 180));
    for (const auto &dimensions : {std::pair{239U, 240U}, {320U, 179U}, {0U, 240U}, {320U, 0U}})
        EXPECT_FALSE(roi->resolve(dimensions.first, dimensions.second));
    const auto onePixel =
        opk::InferenceRegion::parse(R"({"x":0,"y":0,"width":1,"height":1,"units":"pixels"})");
    ASSERT_TRUE(onePixel);
    EXPECT_FALSE(onePixel->sameGeometry(opk::InferenceRegion{}));
    ASSERT_TRUE(onePixel->resolve(320, 240));
    EXPECT_EQ(onePixel->resolve(320, 240)->width, 1U);
    EXPECT_EQ(onePixel->resolve(320, 240)->height, 1U);
    const auto limit = opk::InferenceRegion::parse(
        R"({"x":4294967294,"y":0,"width":1,"height":4294967295,"units":"pixels"})");
    ASSERT_TRUE(limit);
    EXPECT_TRUE(limit->resolve(UINT32_MAX, UINT32_MAX));
    EXPECT_TRUE(opk::InferenceRegion::parse(limit->json().c_str())->sameGeometry(*limit));
}

TEST(InferenceRegion, RejectsInvalidUnitsAndPixelCoordinatesBeforeIntegerConversion) {
    const nlohmann::json valid{
        {"x", 0}, {"y", 0}, {"width", 1}, {"height", 1}, {"units", "pixels"}};
    for (const nlohmann::json &units : {nlohmann::json("Pixels"),
                                        nlohmann::json("auto"),
                                        nlohmann::json(1),
                                        nlohmann::json(nullptr),
                                        nlohmann::json(false),
                                        nlohmann::json::array({"pixels"})}) {
        auto invalid = valid;
        invalid["units"] = units;
        EXPECT_FALSE(opk::InferenceRegion::parse(invalid.dump().c_str())) << invalid;
    }
    for (const auto *const field : {"x", "y", "width", "height"}) {
        for (const auto number : {-1.0, 0.5, 4294967296.0, 1e100}) {
            auto invalid = valid;
            invalid[field] = number;
            EXPECT_FALSE(opk::InferenceRegion::parse(invalid.dump().c_str())) << invalid;
        }
        for (const auto *const token : {"NaN", "Infinity", "1e400", "null", "true", "\"1\""}) {
            auto invalid = valid;
            invalid.erase(field);
            const auto encoded = invalid.dump();
            const auto text =
                encoded.substr(0, encoded.size() - 1) + ",\"" + field + "\":" + token + "}";
            EXPECT_FALSE(opk::InferenceRegion::parse(text.c_str())) << text;
        }
    }
    for (const auto *const field : {"width", "height"}) {
        auto invalid = valid;
        invalid[field] = 0;
        EXPECT_FALSE(opk::InferenceRegion::parse(invalid.dump().c_str()));
    }
    for (const auto *const text :
         {R"({"x":4294967295,"y":0,"width":1,"height":1,"units":"pixels"})",
          R"({"x":0,"y":4294967295,"width":1,"height":1,"units":"pixels"})",
          R"({"x":1,"y":0,"width":4294967295,"height":1,"units":"pixels"})",
          R"({"x":0,"y":1,"width":1,"height":4294967295,"units":"pixels"})",
          R"({"x":0,"y":0,"width":1,"height":1,"units":"pixels","units":"normalized"})",
          R"({"x":0,"x":1,"y":0,"width":1,"height":1,"units":"pixels"})",
          R"({"x":0,"y":0,"width":1,"height":1,"units":"pixels","extra":0})",
          R"({"x":0,"y":0,"width":1,"height":1,"units":"pixels","yUnits":"normalized"})",
          R"({"x":0,"y":0,"width":320,"height":240,"units":"normalized"})"})
        EXPECT_FALSE(opk::InferenceRegion::parse(text)) << text;
}

TEST(InferenceRegion, IndependentExtentsRoundTripAndResolveWideAndTallRectangles) {
    const std::array<opk::InferenceRegion, 2> selections{
        {{.125, .25, .75, .125, true}, {.125, .25, .125, .75, true}}};
    const std::array<opk::PixelRect, 2> expected{{{80, 120, 481, 60}, {80, 120, 80, 359}}};
    for (size_t index = 0; index < selections.size(); ++index) {
        const auto parsed = opk::InferenceRegion::parse(selections[index].json().c_str());
        ASSERT_TRUE(parsed);
        EXPECT_TRUE(parsed->sameGeometry(selections[index]));
        const auto pixels = parsed->resolve(641, 479);
        ASSERT_TRUE(pixels);
        EXPECT_EQ(pixels->x, expected[index].x);
        EXPECT_EQ(pixels->y, expected[index].y);
        EXPECT_EQ(pixels->width, expected[index].width);
        EXPECT_EQ(pixels->height, expected[index].height);
        EXPECT_TRUE(pixels->fitsWithin(641, 479));
        auto changed = *parsed;
        changed.width /= 2;
        EXPECT_FALSE(parsed->sameGeometry(changed));
        changed = *parsed;
        changed.height /= 2;
        EXPECT_FALSE(parsed->sameGeometry(changed));
    }
}

TEST(ImageGeometry, RejectsMissingInvalidAndUnknownSpacesWithoutGuessing) {
    auto box = open_perception_kit::makeBoundingBox(1, 2, 3, 4);
    EXPECT_FALSE(open_perception_kit::projectBoundingBox(*box, 640, 480));
    box->space = open_perception_kit::makeImageSpace(Crop);
    box->units = static_cast<open_perception_kit::metadata::CoordinateUnits>(99);
    EXPECT_FALSE(open_perception_kit::projectBoundingBox(*box, 640, 480));
    box->units = open_perception_kit::metadata::CoordinateUnits::Pixels;
    box->space->origin_x = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(open_perception_kit::projectBoundingBox(*box, 640, 480));
    box->space = open_perception_kit::makeImageSpace(Crop);
    box->space->extent_width = 1000;
    EXPECT_FALSE(open_perception_kit::projectBoundingBox(*box, 640, 480));
}

TEST(ImageGeometry, SubjectLookupCountsBoxAndTrackIdentitiesBeforeGeometryValidation) {
    open_perception_kit::metadata::BoxDetectionsT boxes;
    boxes.layer = open_perception_kit::makeLayerInfo({});
    auto box = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
    box->object = open_perception_kit::makeObjectMeta(7);
    box->box = open_perception_kit::makeImageBoundingBox(Crop, 1, 2, 3, 4);
    boxes.detections.push_back(std::move(box));
    open_perception_kit::FrameResults result;
    result.add(boxes);
    EXPECT_NE(open_perception_kit::findSubjectBox(result, 7), nullptr);
    EXPECT_EQ(open_perception_kit::findSubjectBox(result, 0), nullptr);
    open_perception_kit::metadata::ObjectTracksT tracks;
    auto track = std::make_unique<open_perception_kit::metadata::ObjectTrackT>();
    track->object = open_perception_kit::makeObjectMeta(7);
    track->identity = testTrackIdentity(99);
    track->sample = testTrackingSample(1);
    tracks.tracks.push_back(std::move(track));
    result.add(tracks); // Missing track geometry must not rescue the duplicate object ID.
    EXPECT_EQ(open_perception_kit::findSubjectBox(result, 7), nullptr);
    tracks.tracks[0]->box = open_perception_kit::makeImageBoundingBox(Crop, 1, 2, 3, 4);
    open_perception_kit::FrameResults tracked;
    tracked.add(tracks);
    EXPECT_NE(open_perception_kit::findSubjectBox(tracked, 7), nullptr);
    EXPECT_EQ(open_perception_kit::findSubjectBox(tracked, 99), nullptr);
}

TEST(ImageGeometry, SingleSubjectLookupMatchesIndexWithoutRescuingMalformedDuplicates) {
    using namespace open_perception_kit;
    using namespace open_perception_kit::metadata;
    AudioWindowsT windows;
    auto window = std::make_unique<AudioWindowT>();
    window->object = makeObjectMeta(7);
    window->source_id = "mic";
    window->session_id = "run";
    window->segment_index = 1;
    window->sample_rate_hz = 16000;
    window->window_end_sample = 512;
    windows.windows.push_back(std::move(window));
    FrameContextT video;
    video.video = std::make_unique<VideoFrameContextT>();
    video.video->object = makeObjectMeta(8);
    video.video->original_width = video.video->original_height = 16;
    FrameResults clean;
    clean.add(windows);
    clean.add(video);
    const auto index = indexClassificationSubjects(clean);
    ASSERT_TRUE(findClassificationSubject(clean, 7));
    for (const auto id : {7U, 8U})
        EXPECT_EQ(findClassificationSubject(clean, id), index.at(id));
    EXPECT_FALSE(findClassificationSubject(clean, 0));
    EXPECT_FALSE(findClassificationSubject(clean, 999));
    const auto duplicate = [&](const auto &payload) {
        for (const bool first : {false, true}) {
            FrameResults results;
            if (first)
                results.add(payload);
            results.add(windows);
            if (!first)
                results.add(payload);
            EXPECT_FALSE(findClassificationSubject(results, 7));
            EXPECT_FALSE(indexClassificationSubjects(results).at(7));
        }
    };
    duplicate(windows);
    auto malformed = windows;
    malformed.windows[0]->source_id.clear();
    duplicate(malformed);
    video.video->object->id = 7;
    video.video->original_width = 0;
    duplicate(video);
    FrameContextT audio;
    audio.audio = std::make_unique<AudioFrameContextT>();
    audio.audio->object = makeObjectMeta(7);
    duplicate(audio);
    BoxDetectionsT boxes;
    auto box = std::make_unique<BoxDetectionT>();
    box->object = makeObjectMeta(7); // Missing geometry still participates in identity checks.
    boxes.detections.push_back(std::move(box));
    duplicate(boxes);
    ObjectTracksT tracks;
    auto track = std::make_unique<ObjectTrackT>();
    track->object = makeObjectMeta(7);
    tracks.tracks.push_back(std::move(track));
    duplicate(tracks);
}

TEST(ImageGeometry, TrackerUsesPixelCopiesAndRetainsDetectorCoordinates) {
    open_perception_kit::metadata::BoxDetectionsT payload;
    payload.layer = open_perception_kit::makeLayerInfo({});
    payload.layer->producer = open_perception_kit::makeProducerInfo("detector", "test", "");
    auto detection = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
    detection->object = open_perception_kit::makeObjectMeta(7, 999);
    detection->box = open_perception_kit::makeImageBoundingBox(Crop, .25f, .5f, .5f, .25f, true);
    payload.detections.push_back(std::move(detection));
    open_perception_kit::FrameResults results;
    results.add(std::move(payload));
    const opk::tracker::Config config{.inputProducers = {"detector"},
                                      .producerInstanceId = "tracker"};
    std::unique_ptr<open_perception_kit::metadata::ImageSpaceT> basis;
    const auto copies =
        opk::tracker::frameinputs::collectDetections(results, config, basis).value();
    ASSERT_EQ(copies.size(), 1U);
    EXPECT_FLOAT_EQ(copies[0].box->x, 150);
    EXPECT_FLOAT_EQ(copies[0].box->y, 100);
    EXPECT_EQ(copies[0].box->units, open_perception_kit::metadata::CoordinateUnits::Pixels);
    EXPECT_DOUBLE_EQ(copies[0].box->space->origin_x, 0);
    EXPECT_DOUBLE_EQ(copies[0].box->space->extent_width, 640);
    results.for_each<open_perception_kit::metadata::BoxDetectionsT>([](const auto &original) {
        EXPECT_EQ(original.detections[0]->box->units,
                  open_perception_kit::metadata::CoordinateUnits::Normalized);
        EXPECT_FLOAT_EQ(original.detections[0]->box->x, .25f);
        EXPECT_DOUBLE_EQ(original.detections[0]->box->space->origin_x, 100);
    });
    open_perception_kit::metadata::BoxDetectionsT resized;
    resized.layer = open_perception_kit::makeLayerInfo({});
    resized.layer->producer = open_perception_kit::makeProducerInfo("detector", "test", "");
    auto next = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
    next->object = open_perception_kit::makeObjectMeta(8, 998);
    next->box = open_perception_kit::makeImageBoundingBox({.width = 400,
                                                           .height = 200,
                                                           .frameId = 43,
                                                           .frameWidth = 1280,
                                                           .frameHeight = 960,
                                                           .cropX = 200,
                                                           .cropY = 100},
                                                          .25f,
                                                          .5f,
                                                          .5f,
                                                          .25f,
                                                          true);
    resized.detections.push_back(std::move(next));
    open_perception_kit::FrameResults nextFrame;
    nextFrame.add(resized);
    const auto rescaled =
        opk::tracker::frameinputs::collectDetections(nextFrame, config, basis).value();
    ASSERT_EQ(rescaled.size(), 1U);
    EXPECT_FLOAT_EQ(rescaled[0].box->x, copies[0].box->x);
    EXPECT_FLOAT_EQ(rescaled[0].box->y, copies[0].box->y);
    EXPECT_FLOAT_EQ(rescaled[0].box->width, copies[0].box->width);
    EXPECT_EQ(rescaled[0].box->space->frame_id, 42U);

    std::unique_ptr<open_perception_kit::metadata::ImageSpaceT> filteredBasis;
    opk::DetectionFilter rejectAll;
    rejectAll.filter = [](auto &, const auto &inputs) -> opk::Result<std::vector<bool>> {
        return std::vector<bool>(inputs.size(), false);
    };
    const auto rejected =
        opk::tracker::frameinputs::collectDetections(results, config, filteredBasis, rejectAll);
    ASSERT_TRUE(rejected);
    EXPECT_TRUE(rejected->empty());
    EXPECT_EQ(filteredBasis, nullptr);
    const auto accepted =
        opk::tracker::frameinputs::collectDetections(nextFrame, config, filteredBasis);
    ASSERT_TRUE(accepted);
    ASSERT_EQ(accepted->size(), 1U);
    EXPECT_EQ(accepted->front().box->space->frame_id,
              resized.detections.front()->box->space->frame_id);

    nextFrame.add(resized);
    resized.layer->producer->instance_id = "other-detector";
    nextFrame.add(resized);
    const auto unambiguous =
        opk::tracker::frameinputs::collectDetections(
            nextFrame,
            opk::tracker::Config{.inputProducers = {"detector", "other-detector"}},
            basis)
            .value();
    ASSERT_EQ(unambiguous.size(), 1U);
    EXPECT_EQ(unambiguous.front().object->id, 8U);
}

TEST(ImageGeometry, CropControllerUsesSpatialBasisInsteadOfDerivationParent) {
    open_perception_kit::FrameResults results;
    open_perception_kit::metadata::BoxDetectionsT boxes;
    boxes.layer = open_perception_kit::makeLayerInfo({});
    boxes.layer->producer = open_perception_kit::makeProducerInfo("detector", "test", "");
    auto detection = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
    detection->object = open_perception_kit::makeObjectMeta(7, 999);
    detection->box = open_perception_kit::makeImageBoundingBox(Crop, .25f, .5f, .5f, .25f, true);
    boxes.detections.push_back(std::move(detection));
    results.add(std::move(boxes));
    open_perception_kit::FrameResults decoded(open_perception_kit::serialize(results));
    opk::op::OpChainContext context;
    context.frameResults = &decoded;
    context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
        std::vector<uint8_t>(std::size_t{1280} * 960 * 3), 1280, 960);
    opk::stdop::InferenceControllerOp controller;
    opk::AttributeMap attributes;
    attributes.set("sourceProducer", "detector");
    ASSERT_TRUE(controller.configure(attributes));
    ASSERT_TRUE(controller.process(context));
    ASSERT_EQ(context.inferenceImageCrops.size(), 1U);
    const auto &crop = context.inferenceImageCrops[0];
    EXPECT_EQ(crop.x, 300U);
    EXPECT_EQ(crop.y, 200U);
    EXPECT_EQ(crop.width, 200U);
    EXPECT_EQ(crop.height, 50U);
    EXPECT_EQ(context.inferenceImageCropIds[0], 7U);
}

TEST(ImageGeometry, PromptOnlyControllerSkipsIdleInputBeforeMappingVideo) {
    opk::op::OpChainContext context;
    opk::stdop::InferenceControllerOp controller;
    opk::AttributeMap attributes;
    attributes.set("requirePrompt", true);
    ASSERT_TRUE(controller.configure(attributes));
    const auto absent = controller.process(context);
    ASSERT_TRUE(absent);
    EXPECT_EQ(*absent, opk::op::OpSignal::SkipStage);
}

TEST(ImageGeometry, InputSwitchingSelectsOnlyTheConnectedProducerAndClearsOldCrops) {
    using namespace open_perception_kit;
    using namespace open_perception_kit::metadata;
    FrameResults results;
    for (const auto &id : {std::string{"first"}, std::string{"second"}}) {
        BoxDetectionsT boxes;
        boxes.layer = makeLayerInfo({});
        boxes.layer->producer = makeProducerInfo(id, "test", "");
        auto detection = std::make_unique<BoxDetectionT>();
        detection->object = makeObjectMeta(id == "first" ? 7 : 8);
        detection->box = makeImageBoundingBox(
            {.width = 100, .height = 100, .frameId = 1, .frameWidth = 100, .frameHeight = 100},
            id == "first" ? 10 : 60,
            10,
            20,
            20);
        boxes.detections.push_back(std::move(detection));
        results.add(std::move(boxes));
    }
    opk::op::OpChainContext context;
    context.frameResults = &results;
    context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
        std::vector<uint8_t>(std::size_t{100} * 100 * 3), 100, 100);
    opk::stdop::InferenceControllerOp controller;
    controller.instanceId = "crop";
    opk::AttributeMap attributes;
    ASSERT_TRUE(controller.configure(attributes.set("sourceProducer", "first")));
    ASSERT_TRUE(controller.process(context));
    ASSERT_EQ(context.inferenceImageCropIds, std::vector<uint64_t>{7});
    context.inferenceRegion = opk::PixelRect{20, 0, 40, 100};
    ASSERT_TRUE(controller.process(context));
    ASSERT_EQ(context.inferenceImageCropIds, std::vector<uint64_t>{7});
    EXPECT_EQ(context.inferenceImageCrops[0].x, 20U);
    EXPECT_EQ(context.inferenceImageCrops[0].width, 10U);
    context.inferenceRegion = opk::PixelRect{40, 0, 10, 100};
    ASSERT_TRUE(controller.process(context));
    EXPECT_TRUE(context.inferenceImageCrops.empty());
    context.inferenceRegion.reset();
    const auto type = opk::outputCapability<BoxDetectionsT>().payloadType;
    context.inputBindings = std::make_shared<const std::vector<opk::InputBinding>>(
        std::vector<opk::InputBinding>{{"crop", "input", type, "second"}});
    ASSERT_TRUE(controller.process(context));
    EXPECT_EQ(context.inferenceImageCropIds, std::vector<uint64_t>{8});
    for (const auto &source : {std::string{}, std::string{"unavailable"}}) {
        context.inputBindings = std::make_shared<const std::vector<opk::InputBinding>>(
            std::vector<opk::InputBinding>{{"crop", "input", type, source}});
        ASSERT_TRUE(controller.process(context));
        EXPECT_TRUE(context.inferenceImageCrops.empty());
        EXPECT_TRUE(context.inferenceImageCropIds.empty());
    }
}

TEST(ImageGeometry, FrameIdentityAndPresentationTimeAreSeparateFromCreationTime) {
    open_perception_kit::FrameResults results;
    opk::op::OpChainContext context;
    context.frameResults = &results;
    const auto producer = open_perception_kit::makeProducerInfo("test", "test", "test");
    auto frame = opk::mediaio::PixelBufferVideoFrame::take(std::vector<uint8_t>(12),
                                                           2,
                                                           2,
                                                           opk::RawImagePixelFormat::Rgb,
                                                           0,
                                                           opk::AccessMode::ReadWrite,
                                                           0);
    ASSERT_NE(frame, nullptr);
    context.videoFrames["source"] = std::move(frame);
    const auto id = context.videoFrameId("source", *producer);
    EXPECT_NE(id, 0U);
    EXPECT_EQ(context.videoFrameId("source", *producer), id);
    EXPECT_EQ(results.count<open_perception_kit::metadata::FrameContextT>(), 1U);
    const open_perception_kit::FrameResults decoded(open_perception_kit::serialize(results));
    decoded.for_each<open_perception_kit::metadata::FrameContextT>([id](const auto &payload) {
        ASSERT_NE(payload.video, nullptr);
        EXPECT_EQ(payload.video->presentation_ts_ns.value_or(UINT64_MAX), 0U);
        EXPECT_EQ(payload.video->object->id, id);
        EXPECT_GT(payload.video->object->creation_ts_ns, 0U);
    });
    context.resetVideoFrameIds();
    EXPECT_NE(context.videoFrameId("source", *producer), id);
    auto unknown = opk::mediaio::PixelBufferVideoFrame::take(std::vector<uint8_t>(12), 2, 2);
    ASSERT_NE(unknown, nullptr);
    context.videoFrames["unknown"] = std::move(unknown);
    const auto unknownId = context.videoFrameId("unknown", *producer);
    results.for_each<open_perception_kit::metadata::FrameContextT>(
        [unknownId](const auto &payload) {
            if (payload.video->object->id == unknownId) {
                EXPECT_FALSE(payload.video->presentation_ts_ns.has_value());
            }
        });
}

TEST(ImageGeometry, UltraFaceRemovesLetterboxBeforeProjectingCrop) {
    std::vector<float> scores(std::size_t{4420} * 2);
    std::vector<float> boxes(std::size_t{4420} * 4);
    scores[1] = .99f;
    // Encode one box spanning the central half of the model image at anchor zero.
    boxes[0] = (.5f - .5f / 40) / (.1f * 10 / 320);
    boxes[1] = (.5f - .5f / 30) / (.1f * 10 / 240);
    boxes[2] = std::log(.5f / (10.0f / 320)) / .2f;
    boxes[3] = std::log(.5f / (10.0f / 240)) / .2f;
    opk::TensorView scoreTensor(scores.data(),
                                scores.size() * sizeof(float),
                                opk::Shape(1, 4420, 2),
                                opk::Dtype::Float32,
                                1,
                                0);
    opk::TensorView boxTensor(boxes.data(),
                              boxes.size() * sizeof(float),
                              opk::Shape(1, 4420, 4),
                              opk::Dtype::Float32,
                              1,
                              0);
    opk::AttributeMap attributes;
    opk::TensorParser::Input input(attributes);
    input.inferenceInfo.image = Crop;
    input.inferenceInfo.image.modelWidth = 320;
    input.inferenceInfo.image.modelHeight = 240;
    input.inferenceInfo.image.letterboxTop = 40;
    input.inferenceInfo.image.letterboxBottom = 40;
    input.tensors[0] = &scoreTensor;
    input.tensors[1] = &boxTensor;
    open_perception_kit::FrameResults results;
    opk::stdop::postproc::UltraFaceParser parser;
    ASSERT_TRUE(parser.parse(input, results));
    EXPECT_EQ(results.count<open_perception_kit::metadata::BoxDetectionsT>(), 1U);
    results.for_each<open_perception_kit::metadata::BoxDetectionsT>([](const auto &payload) {
        ASSERT_EQ(payload.detections.size(), 1U);
        const auto pixels =
            open_perception_kit::projectBoundingBox(*payload.detections[0]->box, 640, 480);
        ASSERT_TRUE(pixels.has_value());
        EXPECT_NEAR(pixels.value()[0], 150, .001);
        EXPECT_NEAR(pixels.value()[1], 62.5, .001);
        EXPECT_NEAR(pixels.value()[2], 100, .001);
        EXPECT_NEAR(pixels.value()[3], 75, .001);
    });
}

TEST(ImageGeometry, ScrfdRemovesLetterboxBeforeProjectingCrop) {
    std::vector<float> scores(std::size_t{4} * 4);
    std::vector<float> boxes(std::size_t{4} * 4 * 4);
    scores[10] = .99f;
    std::fill(boxes.begin() + 40, boxes.begin() + 44, 1.0f);
    opk::TensorView scoreTensor(scores.data(),
                                scores.size() * sizeof(float),
                                opk::Shape(1, 4, 4, 1),
                                opk::Dtype::Float32,
                                1,
                                0);
    opk::TensorView boxTensor(boxes.data(),
                              boxes.size() * sizeof(float),
                              opk::Shape(1, 4, 4, 4),
                              opk::Dtype::Float32,
                              1,
                              0);
    opk::AttributeMap attributes;
    opk::TensorParser::Input input(attributes);
    input.inferenceInfo.image = Crop;
    input.inferenceInfo.image.modelWidth = 32;
    input.inferenceInfo.image.modelHeight = 32;
    input.inferenceInfo.image.letterboxTop = 8;
    input.inferenceInfo.image.letterboxBottom = 8;
    input.tensors[0] = &scoreTensor;
    input.tensors[1] = &boxTensor;
    open_perception_kit::FrameResults results;
    opk::stdop::postproc::ScrfdParser parser;
    ASSERT_TRUE(parser.parse(input, results));
    EXPECT_EQ(results.count<open_perception_kit::metadata::BoxDetectionsT>(), 1U);
    results.for_each<open_perception_kit::metadata::BoxDetectionsT>([](const auto &payload) {
        ASSERT_EQ(payload.detections.size(), 1U);
        const auto pixels =
            open_perception_kit::projectBoundingBox(*payload.detections[0]->box, 640, 480);
        ASSERT_TRUE(pixels.has_value());
        const std::array<double, 4> expected{150, 50, 100, 100};
        EXPECT_EQ(pixels.value(), expected);
    });
}

TEST(ImageGeometry, ScrfdRejectsPaddingBeforeFaceLimitAndKeepsOnePixelIntersections) {
    for (const bool padded : {false, true}) {
        for (const bool normalized : {false, true}) {
            SCOPED_TRACE(padded);
            SCOPED_TRACE(normalized);
            std::vector<float> scores(16);
            std::vector<float> boxes(64);
            // Stride 8: the valid box is [15,17) x [15,17) in model pixels.
            scores[10] = .8f;
            std::fill(boxes.begin() + 40, boxes.begin() + 44, .125f);
            if (padded) {
                // A one-pixel-high active strip [15,16). Higher-score boxes are
                // wholly in padding, or merely touch its top/bottom boundary.
                scores[2] = .99f;
                std::fill(boxes.begin() + 8, boxes.begin() + 12, .125f);
                scores[6] = .98f;
                boxes[24] = boxes[26] = .125f;
                boxes[27] = .875f; // y=8, bottom=15.
                scores[14] = .97f;
                boxes[56] = boxes[58] = boxes[59] = .125f;
                boxes[57] = 1; // y=24, top=16.
            }
            opk::TensorView scoreTensor(scores.data(),
                                        scores.size() * sizeof(float),
                                        opk::Shape(1, 4, 4, 1),
                                        opk::Dtype::Float32,
                                        1,
                                        0);
            opk::TensorView boxTensor(boxes.data(),
                                      boxes.size() * sizeof(float),
                                      opk::Shape(1, 4, 4, 4),
                                      opk::Dtype::Float32,
                                      1,
                                      0);
            opk::AttributeMap attributes;
            attributes.set("maxDetections", int64_t{1});
            attributes.set("normalizeOutputCoordinates", normalized);
            opk::TensorParser::Input input(attributes);
            input.inferenceInfo.image = {.width = 32,
                                         .height = padded ? 1U : 32U,
                                         .modelWidth = 32,
                                         .modelHeight = 32,
                                         .letterboxTop = padded ? 15U : 0U,
                                         .letterboxBottom = padded ? 16U : 0U,
                                         .frameId = 42,
                                         .frameWidth = 640,
                                         .frameHeight = 480,
                                         .cropX = 100,
                                         .cropY = 50};
            if (!padded) {
                input.inferenceInfo.image.frameWidth = input.inferenceInfo.image.frameHeight = 32;
                input.inferenceInfo.image.cropX = input.inferenceInfo.image.cropY = 0;
            }
            input.tensors[0] = &scoreTensor;
            input.tensors[1] = &boxTensor;
            opk::stdop::postproc::ScrfdParser parser;
            open_perception_kit::FrameResults results;
            ASSERT_TRUE(parser.parse(input, results));
            ASSERT_EQ(results.count<open_perception_kit::metadata::BoxDetectionsT>(), 1U);
            results.for_each<open_perception_kit::metadata::BoxDetectionsT>(
                [&](const auto &payload) {
                    ASSERT_EQ(payload.detections.size(), 1U);
                    EXPECT_FLOAT_EQ(payload.detections[0]->confidence, .8f);
                    EXPECT_EQ(payload.detections[0]->box->units,
                              normalized
                                  ? open_perception_kit::metadata::CoordinateUnits::Normalized
                                  : open_perception_kit::metadata::CoordinateUnits::Pixels);
                    const auto pixels = open_perception_kit::projectBoundingBox(
                        *payload.detections[0]->box, padded ? 640 : 32, padded ? 480 : 32);
                    ASSERT_TRUE(pixels);
                    const std::array<double, 4> expected =
                        padded ? std::array<double, 4>{115, 50, 2, 1}
                               : std::array<double, 4>{15, 15, 2, 2};
                    EXPECT_EQ(*pixels, expected);
                });
            scores[10] = 0; // Padding alone is a successful empty detection collection.
            results = {};
            ASSERT_TRUE(parser.parse(input, results));
            ASSERT_EQ(results.count<open_perception_kit::metadata::BoxDetectionsT>(), 1U);
            results.for_each<open_perception_kit::metadata::BoxDetectionsT>(
                [](const auto &payload) { EXPECT_TRUE(payload.detections.empty()); });
        }
    }
}
