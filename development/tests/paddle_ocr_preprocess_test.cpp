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

#include "InferenceControllerOp.h"
#include "PaddleOcrPreprocessOp.h"
#include "mediaio/PixelBufferVideoFrame.h"
#include "op/ExecutionSelection.h"
#include "op/OpChainDescriptor.h"
#include "postproc/PaddleOcrDbDetectionParser.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <vector>

namespace {

class FakeInference : public opk::op::Op, public opk::op::OpInterfaceInference {
  public:
    explicit FakeInference(bool detection = false) {
        model.name = "test-paddle";
        opk::ModelInput input;
        input.shape = detection ? opk::Shape(1, 3, 736, 736) : opk::Shape(1, 3, 48, 320);
        input.dataKind = opk::DataKind::ImageBgrChw;
        input.mean = detection ? opk::Colorf{0.485f, 0.456f, 0.406f, 0.0f}
                               : opk::Colorf{0.5f, 0.5f, 0.5f, 0.0f};
        input.std = detection ? opk::Colorf{0.229f, 0.224f, 0.225f, 1.0f}
                              : opk::Colorf{0.5f, 0.5f, 0.5f, 1.0f};
        model.inputs.push_back(input);
        // Guards also verify that preprocessing writes only the selected tensor.
        values.assign(input.shape.getFullValueCount() + 2, 42.0f);
    }
    opk::Result<void> configure(const opk::AttributeMap &) override {
        return {};
    }
    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override {
        return {};
    }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &) override {
        return opk::op::OpSignal::Continue;
    }
    const opk::Model &getModel() const override {
        return model;
    }
    uint8_t *getTensorDataAddress(size_t index) const override {
        lastInputIndex = index;
        return missingBuffer ? nullptr : reinterpret_cast<uint8_t *>(values.data() + 1);
    }
    float at(size_t channel, size_t x, size_t y) const {
        const size_t width = model.inputs.back().shape.dims[3];
        const size_t height = model.inputs.back().shape.dims[2];
        return values[1 + channel * width * height + y * width + x];
    }
    opk::Model model;
    mutable std::vector<float> values;
    mutable size_t lastInputIndex = opk::InvalidTensorIndex;
    bool missingBuffer = false;
};

// Deliberately allows malformed plane descriptions to exercise runtime validation.
class TestFrame : public opk::mediaio::VideoFrame {
  public:
    TestFrame(uint32_t width, uint32_t height) : w(width), h(height), stride(width * 4 + 7) {
        pixels.assign(static_cast<size_t>(stride) * height, 0xcd);
        for (size_t y = 0; y < height; ++y) {
            for (size_t x = 0; x < width; ++x) {
                setPixel(x, y, {10, 100, 240, static_cast<uint8_t>(x + y)});
            }
        }
        views.push_back(opk::mediaio::DataView::host(
            pixels.data(), pixels.size(), stride, opk::AccessMode::Read));
    }
    void setPixel(size_t x, size_t y, const std::array<uint8_t, 4> &pixel) {
        std::copy(pixel.begin(), pixel.end(), pixels.begin() + y * stride + x * 4);
    }
    opk::RawImagePixelFormat format() const noexcept override {
        return pixelFormat;
    }
    uint32_t width() const noexcept override {
        return w;
    }
    uint32_t height() const noexcept override {
        return h;
    }
    opk::mediaio::TimestampNs timestampNs() const noexcept override {
        return 0;
    }
    opk::MemoryType memoryType() const noexcept override {
        return opk::MemoryType::Host;
    }
    std::span<const opk::mediaio::DataView> planes() const noexcept override {
        return views;
    }
    bool canMap(opk::AccessMode) const noexcept override {
        return mappable;
    }
    std::unique_ptr<opk::mediaio::VideoFrame> map(opk::AccessMode access) const override {
        ++mapCount;
        return mappable && access == opk::AccessMode::Read
                   ? opk::mediaio::makeReadOnlyPixelBufferVideoFrame(
                         pixels.data(), pixels.size(), w, h, pixelFormat, stride)
                   : nullptr;
    }
    uint32_t w, h, stride;
    std::vector<uint8_t> pixels;
    std::vector<opk::mediaio::DataView> views;
    opk::RawImagePixelFormat pixelFormat = opk::RawImagePixelFormat::Bgra;
    bool mappable = false;
    mutable size_t mapCount = 0;
};

class PaddleOcrPreprocess : public ::testing::Test {
  protected:
    void prepare(bool detection, uint32_t w = 4, uint32_t h = 2) {
        inference = std::make_unique<FakeInference>(detection);
        opk::AttributeMap attributes;
        attributes.set("mode", detection ? "detection" : "recognition");
        attributes.set("paddingValue", 0.0);
        ASSERT_TRUE(op.configure(attributes));
        inference->instanceId = "paddle";
        ASSERT_TRUE(op.bind(0, {&op, inference.get()}));
        const auto *const image = op.as<opk::op::OpInterfaceImageInputPreprocessor>();
        ASSERT_NE(image, nullptr);
        EXPECT_TRUE(op.supportsStageRole(opk::op::StageRole::ImagePreprocess));
        EXPECT_TRUE(op.supportsStageRole(opk::op::StageRole::IntermediateProcess));
        EXPECT_FALSE(op.supportsStageRole(opk::op::StageRole::InputPreprocess));
        EXPECT_FALSE(op.supportsStageRole(opk::op::StageRole::Postprocess));
        EXPECT_FALSE(op.supportsStageRole(opk::op::StageRole::Controller));
        EXPECT_TRUE(inference->supportsStageRole(opk::op::StageRole::Inference));
        const auto binding = image->getImageInputBinding();
        EXPECT_EQ(binding.inferenceInstance, "paddle");
        ASSERT_EQ(binding.tensorIndices.size(), 1);
        EXPECT_EQ(binding.tensorIndices[0], 0);
        EXPECT_EQ(binding.sourceName, "pipelineVideoFrame");
        frame = std::make_shared<TestFrame>(w, h);
        context.videoFrames["pipelineVideoFrame"] = frame;
        context.inferenceImageCrops = {{0, 0, w, h}};
        context.inferenceImageCropIds = {123};
        context.inferenceInfo.inferElementId = "ocr-demo";
        results = {};
        context.frameResults = &results;
        context.resetVideoFrameIds();
    }
    void run() {
        const auto result = op.process(context);
        ASSERT_TRUE(result) << (result ? "" : result.error().toString());
        EXPECT_EQ(*result, opk::op::OpSignal::Continue);
        EXPECT_EQ(inference->values.front(), 42.0f);
        EXPECT_EQ(inference->values.back(), 42.0f);
    }
    opk::stdop::PaddleOcrPreprocessOp op;
    std::unique_ptr<FakeInference> inference;
    std::shared_ptr<TestFrame> frame;
    opk::op::OpChainContext context;
    open_perception_kit::FrameResults results;
};

TEST_F(PaddleOcrPreprocess, DetectionBoxesFeedRecognitionWithTheSameSourceImageBasis) {
    using namespace open_perception_kit::metadata;
    prepare(true, 64, 32);
    // Exercise the real controller/preprocessor/parser boundary without a model download.
    opk::stdop::InferenceControllerOp wholeFrame;
    const opk::AttributeMap noAttributes;
    ASSERT_TRUE(wholeFrame.configure(noAttributes));
    context.inferenceImageCrops.clear();
    context.inferenceImageCropIds.clear();
    ASSERT_TRUE(wholeFrame.process(context));
    ASSERT_EQ(context.inferenceImageCropIds.size(), 1U);
    const auto frameId = context.inferenceImageCropIds[0];
    run();
    EXPECT_EQ(context.inferenceInfo.image.frameId, frameId);
    EXPECT_EQ(context.inferenceInfo.image.frameWidth, 64U);
    EXPECT_EQ(context.inferenceInfo.image.frameHeight, 32U);

    std::vector<float> probabilities(size_t{736} * 736);
    for (size_t y = 300; y < 400; ++y)
        for (size_t x = 200; x < 500; ++x)
            probabilities[y * 736 + x] = 1;
    opk::TensorView tensor(probabilities.data(),
                           probabilities.size() * sizeof(float),
                           opk::Shape(1, 1, 736, 736),
                           opk::Dtype::Float32,
                           1,
                           0);
    opk::AttributeMap attributes;
    attributes.set("parser", "PaddleOcrDbDetectionParser")
        .set("binaryThreshold", .2)
        .set("confidenceThreshold", .4)
        .set("unclipRatio", 1.4)
        .set("maxCandidates", int64_t{3000})
        .set("minBoxSize", 3.0)
        .set("minExpandedBoxSize", 5.0);
    opk::TensorParser::Input input(attributes);
    input.tensors[0] = &tensor;
    input.inferenceInfo = context.inferenceInfo;
    input.producerInfo.instance_id = "detector/output";
    opk::stdop::postproc::PaddleOcrDbDetectionParser parser;
    ASSERT_TRUE(parser.parse(input, results));
    const open_perception_kit::FrameResults decoded(open_perception_kit::serialize(results));
    decoded.for_each<BoxDetectionsT>([&](const auto &payload) {
        ASSERT_EQ(payload.detections.size(), 1U);
        ASSERT_TRUE(payload.detections[0]->box);
        EXPECT_TRUE(open_perception_kit::projectBoundingBox(*payload.detections[0]->box, 64, 32));
    });

    opk::stdop::InferenceControllerOp regions;
    opk::AttributeMap regionAttributes;
    ASSERT_TRUE(regions.configure(regionAttributes.set("sourceProducer", "detector/output")));
    ASSERT_TRUE(regions.process(context));
    ASSERT_EQ(context.inferenceImageCrops.size(), 1U);
    const auto crop = context.inferenceImageCrops[0];
    const auto subjectId = context.inferenceImageCropIds[0];
    EXPECT_EQ(crop.x, 12U);
    EXPECT_EQ(crop.y, 5U);
    EXPECT_EQ(crop.width, 36U);
    EXPECT_EQ(crop.height, 19U);
    FakeInference recognition;
    opk::stdop::PaddleOcrPreprocessOp recognitionPreprocess;
    opk::AttributeMap recognitionAttributes;
    ASSERT_TRUE(recognitionPreprocess.configure(
        recognitionAttributes.set("mode", "recognition").set("paddingValue", 0.0)));
    ASSERT_TRUE(recognitionPreprocess.bind(0, {&recognitionPreprocess, &recognition}));
    ASSERT_TRUE(recognitionPreprocess.process(context));
    const auto &image = context.inferenceInfo.image;
    EXPECT_EQ(image.frameId, frameId);
    EXPECT_EQ(image.frameWidth, 64U);
    EXPECT_EQ(image.frameHeight, 32U);
    EXPECT_EQ(image.cropX, crop.x);
    EXPECT_EQ(image.cropY, crop.y);
    EXPECT_EQ(image.width, crop.width);
    EXPECT_EQ(image.height, crop.height);
    EXPECT_EQ(context.inferenceInfo.parentId, subjectId);
    EXPECT_EQ(results.count<FrameContextT>(), 1U);

    regions.instanceId = "recognition-input";
    auto filters = std::make_shared<opk::MemberFilters>();
    (*filters)[regions.instanceId].filter =
        [&](auto &, const std::vector<opk::DetectionInfo> &detectionsInFilteringScope) {
            EXPECT_EQ(detectionsInFilteringScope.size(), 1U);
            EXPECT_EQ(detectionsInFilteringScope.at(0).m_objectId, subjectId);
            return std::vector<bool>(detectionsInFilteringScope.size(), false);
        };
    context.runtimeFilterUpdates = filters;
    ASSERT_TRUE(regions.process(context));
    EXPECT_TRUE(context.inferenceImageCrops.empty());
    EXPECT_TRUE(context.inferenceImageCropIds.empty());

    context.runtimeFilterUpdates.reset();
    ASSERT_TRUE(regions.process(context));
    EXPECT_TRUE(context.inferenceImageCrops.empty());
    ASSERT_EQ(results.count<FilteredDetectionsT>(), 1U);
    results.for_each<FilteredDetectionsT>([](const auto &record) {
        ASSERT_TRUE(record.layer && record.layer->producer);
        EXPECT_EQ(record.layer->producer->instance_id, "ocr-demo/recognition-input");
        EXPECT_TRUE(record.layer->producer->component.empty());
        EXPECT_TRUE(record.layer->producer->implementation.empty());
    });
    EXPECT_EQ(results.count<BoxDetectionsT>(), 1U);
}

TEST_F(PaddleOcrPreprocess, DetectionUsesBgrPlanesAndCenteredNormalizedZeroPadding) {
    prepare(true);
    run();
    const auto &image = context.inferenceInfo.image;
    EXPECT_EQ(image.width, 4U);
    EXPECT_EQ(image.height, 2U);
    EXPECT_EQ(image.modelWidth, 736U);
    EXPECT_EQ(image.modelHeight, 736U);
    EXPECT_EQ(image.letterboxLeft, 0U);
    EXPECT_EQ(image.letterboxRight, 0U);
    EXPECT_EQ(image.letterboxTop, 184U);
    EXPECT_EQ(image.letterboxBottom, 184U);
    const std::array<float, 3> expected{(10 / 255.0f - 0.485f) / 0.229f,
                                        (100 / 255.0f - 0.456f) / 0.224f,
                                        (240 / 255.0f - 0.406f) / 0.225f};
    for (size_t c = 0; c < 3; ++c) {
        EXPECT_FLOAT_EQ(inference->at(c, 0, 183), 0);
        EXPECT_FLOAT_EQ(inference->at(c, 0, 184), expected[c]);
        EXPECT_FLOAT_EQ(inference->at(c, 735, 551), expected[c]);
        EXPECT_FLOAT_EQ(inference->at(c, 735, 552), 0);
    }
}

TEST_F(PaddleOcrPreprocess, DetectionHandlesPortraitSquareAndOddPadding) {
    for (const auto dims : {std::array<uint32_t, 2>{2, 4}, {3, 3}, {3, 2}, {1, 2000}}) {
        prepare(true, dims[0], dims[1]);
        run();
        const auto &image = context.inferenceInfo.image;
        if (dims[0] == 2) {
            EXPECT_EQ(image.letterboxLeft, 184U);
            EXPECT_EQ(image.letterboxRight, 184U);
            EXPECT_EQ(image.letterboxTop, 0U);
        } else if (dims[0] == dims[1]) {
            EXPECT_EQ(image.letterboxLeft + image.letterboxRight + image.letterboxTop +
                          image.letterboxBottom,
                      0U);
        } else if (dims[0] == 3) {
            EXPECT_EQ(image.letterboxTop, 122U);
            EXPECT_EQ(image.letterboxBottom, 123U);
        } else {
            EXPECT_EQ(image.letterboxLeft, 367U);
            EXPECT_EQ(image.letterboxRight, 368U);
        }
    }
}

TEST_F(PaddleOcrPreprocess, RecognitionPreservesAspectAndPadsOnlyOnRight) {
    prepare(false);
    run();
    const auto &image = context.inferenceInfo.image;
    EXPECT_EQ(image.modelHeight, 48U);
    EXPECT_EQ(image.modelWidth, 320U);
    EXPECT_EQ(image.letterboxLeft + image.letterboxTop + image.letterboxBottom, 0U);
    EXPECT_EQ(image.letterboxRight, 224U);
    for (size_t c = 0; c < 3; ++c) {
        const std::array<float, 3> values{10, 100, 240};
        EXPECT_FLOAT_EQ(inference->at(c, 0, 0), values[c] / 127.5f - 1);
        EXPECT_FLOAT_EQ(inference->at(c, 95, 47), values[c] / 127.5f - 1);
        EXPECT_FLOAT_EQ(inference->at(c, 96, 0), 0);
        EXPECT_FLOAT_EQ(inference->at(c, 319, 47), 0);
    }
}

TEST_F(PaddleOcrPreprocess, RecognitionRoundsWidthUpAndCompressesLongLinesWithoutClipping) {
    prepare(false, 1, 5);
    run();
    EXPECT_EQ(context.inferenceInfo.image.letterboxRight, 310U); // ceil(48/5) = 10

    prepare(false, 640, 48);
    for (size_t y = 0; y < 48; ++y) {
        frame->setPixel(638, y, {255, 255, 255, 0});
        frame->setPixel(639, y, {255, 255, 255, 0});
    }
    run();
    EXPECT_EQ(context.inferenceInfo.image.letterboxRight, 0U);
    EXPECT_FLOAT_EQ(inference->at(0, 319, 0), 1.0f);
}

TEST_F(PaddleOcrPreprocess, BilinearResizeUsesHalfPixelCentersAndIgnoresAlpha) {
    prepare(false, 2, 2);
    frame->setPixel(0, 0, {0, 20, 40, 255});
    frame->setPixel(1, 0, {48, 68, 88, 0});
    frame->setPixel(0, 1, {96, 116, 136, 0});
    frame->setPixel(1, 1, {144, 164, 184, 255});
    run();
    // Resizing 2x2 to 48x48: destination (23,23) samples (23/48,23/48).
    // The independent linear ramp is 48*x + 96*y = 69 before normalization.
    EXPECT_FLOAT_EQ(inference->at(0, 23, 23), 69.0f / 127.5f - 1);
    EXPECT_FLOAT_EQ(inference->at(1, 23, 23), 89.0f / 127.5f - 1);
    EXPECT_FLOAT_EQ(inference->at(2, 23, 23), 109.0f / 127.5f - 1);
    EXPECT_FLOAT_EQ(inference->at(0, 0, 0), -1);
    EXPECT_FLOAT_EQ(inference->at(2, 47, 47), 184.0f / 127.5f - 1);
}

TEST_F(PaddleOcrPreprocess, CropsUseOffsetsStrideAndMatchingObjectIdsUntilLoopEnds) {
    prepare(false);
    frame->setPixel(2, 1, {255, 0, 128, 0});
    context.inferenceImageCrops.push_back({2, 1, 1, 1});
    context.inferenceImageCropIds.push_back(456);
    run();
    EXPECT_FLOAT_EQ(inference->at(0, 0, 0), 1);
    EXPECT_FLOAT_EQ(inference->at(1, 47, 47), -1);
    EXPECT_EQ(context.inferenceInfo.parentId, 456U);
    EXPECT_EQ(context.inferenceInfo.image.width, 1U);
    EXPECT_EQ(context.inferenceInfo.image.height, 1U);
    EXPECT_EQ(context.inferenceInfo.modelName, "test-paddle");
    EXPECT_EQ(context.inferenceInfo.inferElementId, "ocr-demo");
    ASSERT_EQ(context.inferenceImageCrops.size(), 1U);
    ASSERT_EQ(context.inferenceImageCropIds.size(), 1U);
    run();
    EXPECT_EQ(context.inferenceInfo.parentId, 123U);
    EXPECT_FLOAT_EQ(inference->at(0, 319, 47), 0); // Padding is cleared on every crop.
    const auto finished = op.process(context);
    ASSERT_TRUE(finished);
    EXPECT_EQ(*finished, opk::op::OpSignal::BreakLoop);
}

TEST_F(PaddleOcrPreprocess, SupportsNamedSourceSelectedInputAndReadableMapping) {
    prepare(false);
    opk::AttributeMap attributes;
    attributes.set("mode", "recognition");
    attributes.set("paddingValue", 0.0);
    attributes.set("inputImageSourceName", "ocr-input");
    attributes["inputImageTensorIndex"] = 1;
    ASSERT_TRUE(op.configure(attributes));
    inference->model.inputs.insert(inference->model.inputs.begin(), opk::ModelInput{});
    ASSERT_TRUE(op.bind(0, {&op, inference.get()}));
    context.videoFrames.erase("pipelineVideoFrame");
    context.videoFrames["ocr-input"] = frame;
    frame->views.clear();
    frame->mappable = true;
    frame->setPixel(2, 1, {255, 0, 128, 0});
    context.inferenceImageCrops.push_back({2, 1, 1, 1});
    context.inferenceImageCropIds.push_back(456);
    run();
    EXPECT_EQ(frame->mapCount, 1U);
    EXPECT_EQ(inference->lastInputIndex, 1U);
    EXPECT_FLOAT_EQ(inference->at(0, 0, 0), 1);
    EXPECT_FLOAT_EQ(inference->at(1, 47, 47), -1);
    EXPECT_EQ(context.inferenceInfo.parentId, 456U);
    run();
    EXPECT_EQ(frame->mapCount, 1U); // Every crop reuses the context's readable mapping.
    EXPECT_EQ(context.inferenceInfo.parentId, 123U);
    EXPECT_FLOAT_EQ(inference->at(0, 0, 0), 10 / 127.5f - 1);
}

TEST_F(PaddleOcrPreprocess, CpuMarkerAppliesOnlyToItsPreprocessingRole) {
    for (const bool detection : {false, true}) {
        prepare(detection);
        op.instanceId = "ocr-preprocess";
        opk::op::ExecutionSelection cpuSelection(opk::op::ExecutionMode::Cpu);
        ASSERT_TRUE(cpuSelection.prepareDevice(op, opk::op::StageRole::ImagePreprocess));
        opk::op::ExecutionSelection gpuSelection(opk::op::ExecutionMode::Gpu);
        EXPECT_TRUE(gpuSelection.prepareDevice(op, opk::op::StageRole::IntermediateProcess));
        const auto result = gpuSelection.prepareDevice(op, opk::op::StageRole::ImagePreprocess);
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error().flag, opk::ErrorFlag::InvalidOpChain);
        EXPECT_NE(result.error().toString().find("ocr-preprocess"), std::string::npos);
        EXPECT_NE(result.error().toString().find("execution.preprocessing=cpu"), std::string::npos);
    }
}

TEST_F(PaddleOcrPreprocess, RejectsMissingOrMalformedInputsWithoutConsumingCrops) {
    prepare(false);
    context.inferenceImageCropIds.clear();
    EXPECT_FALSE(op.process(context));
    context.inferenceImageCropIds = {123};
    for (const auto crop : {opk::PixelRect{0, 0, 0, 1},
                            {0, 0, 5, 1},
                            {4, 0, 1, 1},
                            {std::numeric_limits<size_t>::max(), 0, 2, 1}}) {
        context.inferenceImageCrops = {crop};
        EXPECT_FALSE(op.process(context));
        EXPECT_EQ(context.inferenceImageCrops.size(), 1U);
        EXPECT_EQ(context.inferenceImageCropIds.size(), 1U);
    }
    context.inferenceImageCrops = {{0, 0, 4, 2}};
    context.videoFrames.clear();
    EXPECT_FALSE(op.process(context));
    context.videoFrames["pipelineVideoFrame"] = frame;
    frame->pixelFormat = opk::RawImagePixelFormat::Rgb;
    EXPECT_FALSE(op.process(context));
    frame->pixelFormat = opk::RawImagePixelFormat::Bgra;
    frame->views[0] =
        opk::mediaio::DataView::host(frame->pixels.data(), 1, frame->stride, opk::AccessMode::Read);
    EXPECT_FALSE(op.process(context));
    frame->views[0] = opk::mediaio::DataView::host(
        frame->pixels.data(), frame->pixels.size(), 3, opk::AccessMode::Read);
    EXPECT_FALSE(op.process(context));
    frame->views.clear();
    EXPECT_FALSE(op.process(context)); // Mapping is unavailable.
    frame->views.push_back(opk::mediaio::DataView::host(
        frame->pixels.data(), frame->pixels.size(), frame->stride, opk::AccessMode::Write));
    EXPECT_FALSE(op.process(context));
    EXPECT_EQ(context.inferenceImageCrops.size(), 1U);
    EXPECT_EQ(context.inferenceImageCropIds.size(), 1U);
}

TEST_F(PaddleOcrPreprocess, RejectsInvalidConfigurationAndBinding) {
    FakeInference backend;
    EXPECT_FALSE(op.bind(0, {&op, &backend}));
    EXPECT_FALSE(op.process(context));
    EXPECT_FALSE(op.configure({}));
    opk::AttributeMap attributes;
    attributes.set("paddingValue", 0.0);
    for (const auto &bad : {opk::AttributeValue("unknown"), opk::AttributeValue(1)}) {
        attributes["mode"] = bad;
        EXPECT_FALSE(op.configure(attributes));
    }
    attributes.set("mode", "recognition");
    for (const auto &bad :
         {opk::AttributeValue(-1), opk::AttributeValue(16), opk::AttributeValue("0")}) {
        attributes["inputImageTensorIndex"] = bad;
        EXPECT_FALSE(op.configure(attributes));
    }
    attributes.raw().erase("inputImageTensorIndex");
    for (const auto *bad : {"", " leading", "trailing "}) {
        attributes.set("inputImageSourceName", bad);
        EXPECT_FALSE(op.configure(attributes));
    }
    attributes.raw().erase("inputImageSourceName");
    attributes.set("unknown", true);
    EXPECT_FALSE(op.configure(attributes));
    attributes.raw().erase("unknown");
    ASSERT_TRUE(op.configure(attributes));
    EXPECT_FALSE(op.bind(0, {}));
    EXPECT_FALSE(op.bind(0, {&op}));
    EXPECT_FALSE(op.bind(std::numeric_limits<size_t>::max(), {&op}));
    EXPECT_FALSE(op.bind(0, {&op, nullptr}));
    EXPECT_FALSE(op.bind(0, {&op, &op}));
    backend.model.inputs[0].shape = opk::Shape(1, 1, 48, 320);
    EXPECT_FALSE(op.bind(0, {&op, &backend}));
    backend.model.inputs[0].shape = opk::Shape(1, 3, 48, 320);
    backend.model.inputs[0].valueType = opk::Dtype::Uint8;
    EXPECT_FALSE(op.bind(0, {&op, &backend}));
    backend.model.inputs[0].valueType = opk::Dtype::Float32;
    backend.model.inputs[0].dataKind = opk::DataKind::ImageRgbChw;
    EXPECT_FALSE(op.bind(0, {&op, &backend}));
    backend.model.inputs[0].dataKind = opk::DataKind::ImageBgrChw;
    backend.missingBuffer = true;
    EXPECT_FALSE(op.bind(0, {&op, &backend}));
    backend.missingBuffer = false;
    ASSERT_TRUE(op.bind(0, {&op, &backend}));
    backend.missingBuffer = true;
    context.inferenceImageCrops = {{0, 0, 1, 1}};
    context.inferenceImageCropIds = {1};
    context.videoFrames["pipelineVideoFrame"] = std::make_shared<TestFrame>(1, 1);
    EXPECT_FALSE(op.process(context));
}

} // namespace

class SubstituteImagePreprocessor final : public opk::op::Op,
                                          public opk::op::OpInterfaceImageInputPreprocessor {
  public:
    opk::Result<void> configure(const opk::AttributeMap &) override {
        return {};
    }
    opk::Result<void> bind(const size_t, const std::vector<opk::op::Op *> &) override {
        return {};
    }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &) override {
        return opk::op::OpSignal::Continue;
    }
    opk::op::InferenceInputBinding getImageInputBinding() const override {
        static constexpr std::array<size_t, 1> image{0};
        return {"detector", "pipelineVideoFrame", image};
    }
};

TEST(ExecutionSelection, VendorImageWriterRequiresGpuDeviceInterface) {
    SubstituteImagePreprocessor writer;
    opk::op::ExecutionSelection cpu(opk::op::ExecutionMode::Cpu);
    ASSERT_TRUE(cpu.prepareDevice(writer, opk::op::StageRole::ImagePreprocess));
    opk::op::ExecutionSelection gpu(opk::op::ExecutionMode::Gpu);
    EXPECT_FALSE(gpu.prepareDevice(writer, opk::op::StageRole::ImagePreprocess));
    EXPECT_TRUE(gpu.prepareDevice(writer, opk::op::StageRole::IntermediateProcess));
}

class GenericImagePreprocess : public ::testing::Test {
  protected:
    void SetUp() override {
        const auto loaded = operation.bind("opk-std-ops", "GenericImagePreprocess");
        ASSERT_TRUE(loaded) << loaded.error().info;
        inference.instanceId = "detector";
        inference.model.inputs.front() = {};
        inference.model.inputs.front().dataKind = opk::DataKind::ImageRgbChw;
        inference.model.inputs.front().shape = opk::Shape(1, 3, 2, 3);
    }

    FakeInference inference;
    opk::op::OpRef operation;
    opk::op::OpChainContext context;
};

TEST_F(GenericImagePreprocess, SkipsUnwritableDestinationOnlyDuringDiscovery) {
    auto bgra = inference.model.inputs.front();
    bgra.dataKind = opk::DataKind::ImageBgraHwc;
    bgra.shape = opk::Shape(1, 4, 4, 4);
    inference.model.inputs.insert(inference.model.inputs.begin(), bgra);
    for (const auto *const sampling : {"nearest", "bilinear"}) {
        opk::AttributeMap attributes;
        attributes.set("sampling", sampling);
        ASSERT_TRUE(operation->configure(attributes));
        ASSERT_TRUE(operation->bind(0, {operation.operator->(), &inference}));
        EXPECT_EQ(operation->as<opk::op::OpInterfaceImageInputPreprocessor>()
                      ->getImageInputBinding()
                      .tensorIndices.front(),
                  1U);
        attributes.set("inputImageTensorIndex", int64_t{0});
        ASSERT_TRUE(operation->configure(attributes));
        EXPECT_FALSE(operation->bind(0, {operation.operator->(), &inference}));
    }
}

TEST_F(GenericImagePreprocess, CropsPaddedRowsAndPublishesMatchingGeometry) {
    // The Op owns crop byte offsets and metadata outside the interpolation kernels.
    constexpr size_t stride = 20;
    constexpr size_t pixelsPerRow = 4;
    std::vector<uint8_t> bytes(stride * 4, 255);
    for (size_t y = 0; y < 4; ++y) {
        for (size_t x = 0; x < pixelsPerRow; ++x) {
            const size_t offset = y * stride + x * 4;
            for (size_t channel = 0; channel < 3; ++channel) {
                bytes[offset + channel] = static_cast<uint8_t>(16 * y + 4 * x + channel);
            }
        }
    }
    context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
        std::move(bytes), pixelsPerRow, 4, opk::RawImagePixelFormat::Bgra, stride);
    for (const std::string sampling : {"", "nearest", "bilinear"}) {
        SCOPED_TRACE(sampling);
        opk::AttributeMap attributes;
        if (!sampling.empty()) {
            attributes.set("sampling", sampling);
        }
        ASSERT_TRUE(operation->configure(attributes));
        ASSERT_TRUE(operation->bind(0, {operation.operator->(), &inference}));
        context.inferenceImageCrops = {{1, 1, 2, 2}};
        context.inferenceImageCropIds = {123U};
        ASSERT_TRUE(operation->process(context));
        const auto &image = context.inferenceInfo.image;
        EXPECT_EQ(image.cropX, 1U);
        EXPECT_EQ(image.cropY, 1U);
        EXPECT_EQ(image.width, 2U);
        EXPECT_EQ(image.height, 2U);
        EXPECT_EQ(image.frameWidth, 4U);
        EXPECT_EQ(image.frameHeight, 4U);
        EXPECT_EQ(image.modelWidth, 3U);
        EXPECT_EQ(image.modelHeight, 2U);
        EXPECT_EQ(image.letterboxLeft + image.letterboxRight + image.letterboxTop +
                      image.letterboxBottom,
                  0U);
        EXPECT_EQ(context.inferenceInfo.parentId, 123U);
        for (size_t channel = 0; channel < 3; ++channel) {
            const std::array<size_t, 3> columns{0, sampling == "bilinear" ? 2U : 0U, 4};
            for (size_t y = 0; y < 2; ++y) {
                for (size_t x = 0; x < columns.size(); ++x) {
                    const float expected =
                        static_cast<float>(20 + 16 * y + columns[x] + (2 - channel)) / 255.0F;
                    EXPECT_FLOAT_EQ(inference.at(channel, x, y), expected);
                }
            }
        }
    }
}

TEST_F(GenericImagePreprocess, ReportsUnsupportedBilinearSourceBeforeCropValidation) {
    context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
        std::vector<uint8_t>(16, 0), 4, 2, opk::RawImagePixelFormat::Yuy2);
    ASSERT_NE(context.videoFrames.at("pipelineVideoFrame"), nullptr);
    opk::AttributeMap attributes;
    attributes.set("sampling", "bilinear");
    ASSERT_TRUE(operation->configure(attributes));
    ASSERT_TRUE(operation->bind(0, {operation.operator->(), &inference}));
    context.inferenceImageCrops = {{0, 0, 4, 2}};
    context.inferenceImageCropIds = {123U};
    const auto result = operation->process(context);
    ASSERT_FALSE(result);
    EXPECT_NE(result.error().info.find("Yuy2"), std::string::npos);
}

#ifdef OPK_GPU_OPS
TEST(ImagePreprocessRoles, GpuReplacementExposesSelectedImageBindingWithoutDeviceSetup) {
    opk::op::ExecutionSelection cpu(opk::op::ExecutionMode::Cpu);
    auto cpuOp = cpu.loadOperation("opk-std-ops", "GenericImagePreprocess", "preprocess");
    ASSERT_TRUE(cpuOp) << cpuOp.error().info;
    opk::AttributeMap nearest;
    nearest.set("sampling", "nearest");
    ASSERT_TRUE((*cpuOp)->configure({}));
    ASSERT_TRUE((*cpuOp)->configure(nearest));

    opk::op::ExecutionSelection gpu(opk::op::ExecutionMode::Gpu);
    auto loaded = gpu.loadOperation("opk-std-ops", "GenericImagePreprocess", "preprocess");
    ASSERT_TRUE(loaded) << loaded.error().info;
    auto &operation = *loaded;
    EXPECT_TRUE(operation->supportsStageRole(opk::op::StageRole::ImagePreprocess));
    EXPECT_FALSE(operation->supportsStageRole(opk::op::StageRole::Inference));
    EXPECT_FALSE(operation->supportsStageRole(opk::op::StageRole::Controller));
    opk::AttributeMap attributes;
    attributes.set("inputImageSourceName", "reference");
    attributes.set("inputImageTensorIndex", int64_t{0});
    ASSERT_TRUE(operation->configure(attributes));
    attributes.set("sampling", "bilinear");
    const auto bilinear = operation->configure(attributes);
    ASSERT_FALSE(bilinear);
    EXPECT_NE(bilinear.error().info.find("CPU"), std::string::npos);
    attributes.set("sampling", "nearest");
    ASSERT_TRUE(operation->configure(attributes));
    FakeInference inference;
    inference.instanceId = "detector";
    inference.model.inputs[0].dataKind = opk::DataKind::ImageRgbChw;
    ASSERT_TRUE(operation->bind(0, {operation.operator->(), &inference}));
    const auto *const image = operation->as<opk::op::OpInterfaceImageInputPreprocessor>();
    ASSERT_NE(image, nullptr);
    const auto binding = image->getImageInputBinding();
    EXPECT_EQ(binding.inferenceInstance, "detector");
    EXPECT_EQ(binding.sourceName, "reference");
    ASSERT_EQ(binding.tensorIndices.size(), 1);
    EXPECT_EQ(binding.tensorIndices[0], 0);
    ASSERT_TRUE(operation->configure(attributes));
    EXPECT_TRUE(image->getImageInputBinding().inferenceInstance.empty());

    auto bgra = inference.model.inputs.front();
    bgra.dataKind = opk::DataKind::ImageBgraHwc;
    bgra.shape = opk::Shape(1, 4, 4, 4);
    inference.model.inputs.insert(inference.model.inputs.begin(), bgra);
    EXPECT_FALSE(operation->bind(0, {operation.operator->(), &inference}));
    ASSERT_TRUE(operation->configure({}));
    ASSERT_TRUE(operation->bind(0, {operation.operator->(), &inference}));
    EXPECT_EQ(image->getImageInputBinding().tensorIndices.front(), 1U);
}
#endif
