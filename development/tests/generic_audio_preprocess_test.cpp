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

#include "GenericAudioPreprocessOp.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
#include <string_view>

namespace {
class Inference : public opk::op::Op, public opk::op::OpInterfaceInference {
  public:
    opk::Model model;
    mutable std::vector<float> data = std::vector<float>(4);
    bool missing = false;
    uint8_t *destinationOverride = nullptr;
    mutable size_t lastTensorIndex = opk::InvalidTensorIndex;
    Inference() {
        opk::ModelInput input;
        input.dataKind = opk::DataKind::AudioPcm;
        input.shape = opk::Shape(1, 4);
        model.inputs.push_back(input);
        model.name = "audio";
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
    uint8_t *getTensorDataAddress(const size_t index) const override {
        lastTensorIndex = index;
        return missing               ? nullptr
               : destinationOverride ? destinationOverride
                                     : reinterpret_cast<uint8_t *>(data.data());
    }
};

opk::AttributeMap pcmNormalization(const double epsilon = 1e-10) {
    opk::AttributeMap attributes;
    auto normalization = std::make_shared<opk::AttributeMap>();
    normalization->set("kind", "window");
    normalization->set("epsilon", epsilon);
    attributes.setObject("pcmNormalization", normalization);
    return attributes;
}

TEST(GenericAudioPreprocess, NormalizesWrappedPcmIntoUnalignedStorage) {
    Inference inference;
    std::array<uint8_t, 17> storage{};
    inference.destinationOverride = storage.data() + 1;
    opk::stdop::GenericAudioPreprocessOp pre;
    ASSERT_TRUE(pre.configure(pcmNormalization()));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    opk::PcmRingBuffer ring(5);
    ASSERT_TRUE(ring.append(std::array<float, 4>{0, 1, 2, 3}));
    ASSERT_TRUE(ring.append(std::array<float, 3>{4, 5, 6}));
    const auto window = ring.window(3, 4);
    ASSERT_TRUE(window);
    opk::op::OpChainContext ctx;
    ctx.pcmViews.emplace("pipelineAudioData", *window);
    ctx.inferenceInfo.audio.hopSampleCount = 2;
    ctx.inferenceInfo.audio.windowStartTimestampNs = 123;
    ASSERT_TRUE(pre.process(ctx));
    std::array<float, 4> actual{};
    std::memcpy(actual.data(), storage.data() + 1, 16);
    ASSERT_TRUE(ctx.inferenceInfo.audio.pcmRms);
    EXPECT_NEAR(*ctx.inferenceInfo.audio.pcmRms, std::sqrt(21.5), 1e-12);
    // [3,4,5,6]: mean 4.5, unbiased variance 5/3 (not population variance).
    const std::array<float, 4> expected{-1.161895004f, -0.387298335f, 0.387298335f, 1.161895004f};
    for (size_t i = 0; i < actual.size(); ++i)
        EXPECT_NEAR(actual[i], expected[i], 1e-6f);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartTimestampNs, 123);
    EXPECT_EQ(ctx.inferenceInfo.audio.hopSampleCount, 2);
    ASSERT_TRUE(pre.process(ctx)); // No persistent normalization history.
}

TEST(GenericAudioPreprocess, NormalizesCrepeWindowAndHandlesConstantAndTinySignals) {
    Inference inference;
    inference.model.inputs[0].shape = opk::Shape(1, 1024);
    inference.data.resize(1024);
    opk::stdop::GenericAudioPreprocessOp pre;
    ASSERT_TRUE(pre.configure(pcmNormalization()));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    for (const float amplitude : {0.0f, 1.0f, 1e-12f, std::numeric_limits<float>::max()}) {
        std::vector<float> input(1024);
        for (size_t i = 0; i < input.size(); ++i)
            input[i] = i % 2 ? amplitude : -amplitude;
        opk::PcmRingBuffer ring(1024);
        ASSERT_TRUE(ring.append(input));
        opk::op::OpChainContext ctx;
        ctx.pcmViews.emplace("pipelineAudioData", ring.view());
        ctx.inferenceInfo.audio.hopSampleCount = 160;
        ASSERT_TRUE(pre.process(ctx));
        ASSERT_TRUE(ctx.inferenceInfo.audio.pcmRms);
        // Summing 1024 squared samples introduces small relative rounding error.
        EXPECT_NEAR(*ctx.inferenceInfo.audio.pcmRms,
                    static_cast<double>(amplitude),
                    static_cast<double>(amplitude) * 1e-12);
        const float expected = amplitude == 0 ? 0 : amplitude < 1e-10f ? .01f : .999511599f;
        for (size_t i = 0; i < input.size(); ++i) {
            EXPECT_TRUE(std::isfinite(inference.data[i]));
            EXPECT_NEAR(inference.data[i], i % 2 ? expected : -expected, 1e-6f);
        }
    }
    opk::PcmRingBuffer constant(1024);
    ASSERT_TRUE(constant.append(std::vector<float>(1024, 7.0f)));
    opk::op::OpChainContext ctx;
    ctx.pcmViews.emplace("pipelineAudioData", constant.view());
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, std::vector<float>(1024, 0));
}

TEST(GenericAudioPreprocess, RejectsInvalidPcmNormalization) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    for (const double epsilon : {0.0,
                                 -1.0,
                                 std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN()})
        EXPECT_FALSE(pre.configure(pcmNormalization(epsilon)));
    auto attributes = pcmNormalization();
    attributes.set("contextSampleCount", int64_t{1});
    EXPECT_FALSE(pre.configure(attributes));
    attributes = pcmNormalization();
    attributes.setObject("logMel", std::make_shared<opk::AttributeMap>());
    EXPECT_FALSE(pre.configure(attributes));
    ASSERT_TRUE(pre.configure(pcmNormalization()));
    inference.model.inputs[0].shape = opk::Shape(1, 1);
    EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    inference.model.inputs[0].shape = opk::Shape(1, 4);
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    opk::PcmRingBuffer ring(4);
    ASSERT_TRUE(ring.append(std::array<float, 4>{1, 2, 3, std::numeric_limits<float>::infinity()}));
    opk::op::OpChainContext ctx;
    ctx.pcmViews.emplace("pipelineAudioData", ring.view());
    const auto original = inference.data;
    ctx.inferenceInfo.audio.pcmRms = 1.0;
    EXPECT_FALSE(pre.process(ctx));
    EXPECT_FALSE(ctx.inferenceInfo.audio.pcmRms);
    EXPECT_EQ(inference.data, original);
}

TEST(GenericAudioPreprocess, CopiesWrappedWindowAndPreservesTiming) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    ASSERT_TRUE(pre.configure({}));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    opk::PcmRingBuffer ring(5);
    ASSERT_TRUE(ring.append(std::array<float, 4>{0, 1, 2, 3}));
    ASSERT_TRUE(ring.append(std::array<float, 3>{4, 5, 6}));
    opk::op::OpChainContext ctx;
    const auto window1 = ring.window(3, 4);
    if (!window1.has_value())
        FAIL() << "Expected window1 to contain a value";
    ctx.pcmViews.emplace("pipelineAudioData", *window1);
    ctx.inferenceInfo.audio.hopSampleCount = 2;
    ctx.inferenceInfo.audio.windowStartTimestampNs = 0;
    ctx.inferenceInfo.audio.discontinuity = true;
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, (std::vector<float>{3, 4, 5, 6}));
    ASSERT_TRUE(ctx.inferenceInfo.audio.pcmRms);
    EXPECT_NEAR(*ctx.inferenceInfo.audio.pcmRms, std::sqrt(21.5), 1e-12);
    EXPECT_EQ(ctx.inferenceInfo.modelName, "audio");
    EXPECT_EQ(ctx.inferenceInfo.audio.hopSampleCount, 2);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartTimestampNs, 0);
    EXPECT_TRUE(ctx.inferenceInfo.audio.discontinuity);
}

TEST(GenericAudioPreprocess, RejectsMissingWrongSizeAndNullDestinationWithoutWriting) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::op::OpChainContext ctx;
    EXPECT_FALSE(pre.process(ctx));
    ASSERT_TRUE(pre.configure({}));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_FALSE(pre.process(ctx));
    opk::PcmRingBuffer ring(5);
    ASSERT_TRUE(ring.append(std::array<float, 5>{1, 2, 3, 4, 5}));
    ctx.pcmViews.emplace("pipelineAudioData", ring.view());
    EXPECT_FALSE(pre.process(ctx));
    const auto window2 = ring.latest(3);
    if (!window2.has_value())
        FAIL() << "Expected window2 to contain a value";
    ctx.pcmViews.insert_or_assign("pipelineAudioData", *window2);
    EXPECT_FALSE(pre.process(ctx));
    const auto window3 = ring.latest(4);
    if (!window3.has_value())
        FAIL() << "Expected window3 to contain a value";
    ctx.pcmViews.insert_or_assign("pipelineAudioData", *window3);
    inference.missing = true;
    EXPECT_FALSE(pre.process(ctx));
    EXPECT_EQ(inference.data, std::vector<float>(4));
}

TEST(GenericAudioPreprocess, ValidatesBindingAndTensorContract) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    EXPECT_FALSE(pre.bind(0, {}));
    EXPECT_FALSE(pre.bind(0, {&pre}));
    EXPECT_FALSE(pre.bind(0, {&pre, &pre}));
    auto dynamicShape = opk::Shape(1, 4);
    dynamicShape.dims[1] = -1;
    for (const auto shape : {opk::Shape(), opk::Shape(2, 4), dynamicShape}) {
        inference.model.inputs[0].shape = shape;
        EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    }
    inference.model.inputs[0].shape = opk::Shape(4);
    inference.model.inputs[0].valueType = opk::Dtype::Uint8;
    EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    inference.model.inputs[0].valueType = opk::Dtype::Float32;
    inference.model.inputs[0].dataKind = opk::DataKind::AudioLogMel;
    inference.model.inputs[0].shape = opk::Shape(1, 1, 24);
    EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    inference.model.inputs[0].dataKind = opk::DataKind::AudioPcm;
    inference.model.inputs[0].shape = opk::Shape(4);
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
}

TEST(GenericAudioPreprocess, ExplicitSelectionAndCustomSource) {
    Inference inference;
    inference.model.inputs.push_back(inference.model.inputs[0]);
    opk::stdop::GenericAudioPreprocessOp pre;
    EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    opk::AttributeMap attrs;
    attrs.raw()["inputAudioTensorIndex"] = 1;
    attrs.raw()["inputAudioSourceName"] = "custom";
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    opk::PcmRingBuffer ring(4);
    ASSERT_TRUE(ring.append(std::array<float, 4>{1, 2, 3, 4}));
    opk::op::OpChainContext ctx;
    ctx.pcmViews.emplace("custom", ring.view());
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, (std::vector<float>{1, 2, 3, 4}));
    attrs.raw()["inputAudioTensorIndex"] = 99;
    ASSERT_TRUE(pre.configure(attrs));
    EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    attrs.raw()["inputAudioTensorIndex"] = -2;
    EXPECT_FALSE(pre.configure(attrs));
}
void setPcmPadding(opk::AttributeMap &attrs, const int64_t left, const int64_t right) {
    auto padding = std::make_shared<opk::AttributeMap>();
    padding->set("leftSamples", left);
    padding->set("rightSamples", right);
    attrs.setObject("pcmPadding", padding);
}

TEST(GenericAudioPreprocess, PadsWrappedPcmAndPreservesRms) {
    Inference inference;
    inference.model.inputs[0].shape = opk::Shape(1, 7);
    inference.data.assign(7, 9.0f);
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    setPcmPadding(attrs, 2, 1);
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 4u);

    opk::PcmRingBuffer ring(5);
    ASSERT_TRUE(ring.append(std::array<float, 3>{}));
    ASSERT_TRUE(ring.append(std::array<float, 4>{1, 2, 3, 4}));
    const auto pcm = ring.latest(4);
    ASSERT_TRUE(pcm);
    ASSERT_FALSE(pcm->second().empty());
    opk::op::OpChainContext ctx;
    ctx.pcmViews.emplace("pipelineAudioData", *pcm);
    ctx.inferenceInfo.audio.hopSampleCount = 4;
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, (std::vector<float>{0, 0, 1, 2, 3, 4, 0}));
    ASSERT_TRUE(ctx.inferenceInfo.audio.pcmRms);
    EXPECT_NEAR(*ctx.inferenceInfo.audio.pcmRms, std::sqrt(7.5), 1e-12);

    alignas(float) std::array<uint8_t, 7 * sizeof(float) + 1> storage;
    storage.fill(0xAB);
    const auto original = storage;
    inference.destinationOverride = storage.data() + 1;
    EXPECT_FALSE(pre.process(ctx));
    EXPECT_EQ(storage, original);
}

TEST(GenericAudioPreprocess, PaddingPreservesPreEmphasisHistoryAndReset) {
    Inference inference;
    inference.model.inputs[0].shape = opk::Shape(1, 5);
    inference.data.assign(5, 9.0f);
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    setPcmPadding(attrs, 1, 2);
    attrs.set("preEmphasis", 0.5);
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 2u);
    opk::PcmRingBuffer ring(2);
    ASSERT_TRUE(ring.append(std::array<float, 2>{1, 2}));
    opk::op::OpChainContext ctx;
    ctx.inferenceInfo.audio.hopSampleCount = 2;
    ctx.pcmViews.emplace("pipelineAudioData", ring.view());
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, (std::vector<float>{0, 1, 1.5f, 0, 0}));

    ASSERT_TRUE(ring.append(std::array<float, 2>{3, 4}));
    ctx.pcmViews.insert_or_assign("pipelineAudioData", ring.view());
    ASSERT_TRUE(pre.process(ctx));
    // Use the last real original sample (2), not a padding zero or filtered sample.
    EXPECT_EQ(inference.data, (std::vector<float>{0, 2, 2.5f, 0, 0}));
    ctx.inferenceInfo.audio.discontinuity = true;
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, (std::vector<float>{0, 3, 2.5f, 0, 0}));
}

TEST(GenericAudioPreprocess, PaddingMustLeaveRoomForAudio) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    for (const int left : {2, 4, 5}) {
        setPcmPadding(attrs, left, 2);
        ASSERT_TRUE(pre.configure(attrs));
        EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    }
    setPcmPadding(attrs, 0, 0);
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 4u);
}

TEST(GenericAudioPreprocess, RejectsInvalidPaddingConfiguration) {
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    attrs.set("pcmPadding", int64_t{256});
    EXPECT_FALSE(pre.configure(attrs));
    setPcmPadding(attrs, -1, 0);
    EXPECT_FALSE(pre.configure(attrs));
    setPcmPadding(attrs, 1, 1);
    attrs.set("contextSampleCount", int64_t{1});
    EXPECT_FALSE(pre.configure(attrs));
    attrs = pcmNormalization();
    setPcmPadding(attrs, 1, 1);
    EXPECT_FALSE(pre.configure(attrs));
}

TEST(GenericAudioPreprocess, PreEmphasisRejectsUnalignedOutputWithoutWriting) {
    Inference inference;
    alignas(float) std::array<uint8_t, 4 * sizeof(float) + 1> storage;
    storage.fill(0xAB);
    const auto original = storage;
    inference.destinationOverride = storage.data() + 1;

    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    attrs.set("preEmphasis", 0.97);
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));

    opk::PcmRingBuffer ring(4);
    ASSERT_TRUE(ring.append(std::array<float, 4>{1.0f, 0.5f, 0.0f, -0.5f}));
    opk::op::OpChainContext ctx;
    ctx.pcmViews.emplace("pipelineAudioData", ring.view());
    ctx.inferenceInfo.audio.hopSampleCount = 4;
    EXPECT_FALSE(pre.process(ctx));
    EXPECT_EQ(storage, original);

    // Retry the same window with valid storage: the failed call must not advance history.
    inference.destinationOverride = nullptr;
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_FLOAT_EQ(inference.data[0], 1.0f);
    EXPECT_NEAR(inference.data[1], -0.47f, 1e-6f);
    EXPECT_NEAR(inference.data[2], -0.485f, 1e-6f);
    EXPECT_FLOAT_EQ(inference.data[3], -0.5f);
}

TEST(GenericAudioPreprocess, PreEmphasisPreservesHistoryAndResetsAtDiscontinuity) {
    Inference inference;
    inference.model.inputs[0].shape = opk::Shape(1, 2);
    inference.data.resize(2);
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    attrs.set("preEmphasis", 0.97);
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 2u);

    opk::PcmRingBuffer ring(4);
    ASSERT_TRUE(ring.append(std::array<float, 2>{1.0f, 0.5f}));
    const auto first = ring.latest(2);
    ASSERT_TRUE(first);
    opk::op::OpChainContext ctx;
    ctx.inferenceInfo.audio.hopSampleCount = 2;
    ctx.inferenceInfo.audio.discontinuity = false;
    ctx.pcmViews.emplace("pipelineAudioData", *first);
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_FLOAT_EQ(inference.data[0], 1.0f);
    EXPECT_NEAR(inference.data[1], -0.47f, 1e-6f);

    ASSERT_TRUE(ring.append(std::array<float, 2>{0.0f, -0.5f}));
    const auto second = ring.latest(2);
    ASSERT_TRUE(second);
    ctx.pcmViews.insert_or_assign("pipelineAudioData", *second);
    ASSERT_TRUE(pre.process(ctx));
    // The predecessor is the original 0.5 sample, not the filtered -0.47 value.
    EXPECT_NEAR(inference.data[0], -0.485f, 1e-6f);
    EXPECT_FLOAT_EQ(inference.data[1], -0.5f);

    // Replay the second window as the beginning of a new stream.
    ctx.inferenceInfo.audio.discontinuity = true;
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_FLOAT_EQ(inference.data[0], 0.0f);
    EXPECT_FLOAT_EQ(inference.data[1], -0.5f);
}

TEST(GenericAudioPreprocess, PreEmphasisRejectsOverlappingCadenceWithoutAdvancingHistory) {
    Inference inference;
    inference.model.inputs[0].shape = opk::Shape(1, 2);
    inference.data.resize(2);
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    attrs.set("preEmphasis", 0.97);
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));

    opk::PcmRingBuffer ring(4);
    ASSERT_TRUE(ring.append(std::array<float, 4>{1.0f, 0.5f, 0.0f, -0.5f}));
    const auto first = ring.window(0, 2);
    const auto overlap = ring.window(1, 2);
    const auto next = ring.window(2, 2);
    ASSERT_TRUE(first);
    ASSERT_TRUE(overlap);
    ASSERT_TRUE(next);
    opk::op::OpChainContext ctx;
    ctx.inferenceInfo.audio.hopSampleCount = 2;
    ctx.pcmViews.emplace("pipelineAudioData", *first);
    ASSERT_TRUE(pre.process(ctx));
    const auto previousOutput = inference.data;

    // Reject an overlapping hop even when the supplied start position is otherwise valid.
    ctx.pcmViews.insert_or_assign("pipelineAudioData", *next);
    ctx.inferenceInfo.audio.hopSampleCount = 1;
    EXPECT_FALSE(pre.process(ctx));
    EXPECT_EQ(inference.data, previousOutput);

    // A nominally valid hop must not allow an overlapping window position either.
    ctx.inferenceInfo.audio.hopSampleCount = 2;
    ctx.pcmViews.insert_or_assign("pipelineAudioData", *overlap);
    EXPECT_FALSE(pre.process(ctx));
    EXPECT_EQ(inference.data, previousOutput);

    ctx.pcmViews.insert_or_assign("pipelineAudioData", *next);
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_NEAR(inference.data[0], -0.485f, 1e-6f);
    EXPECT_FLOAT_EQ(inference.data[1], -0.5f);
}

TEST(GenericAudioPreprocess, PreEmphasisRejectsPositionGapUnlessDiscontinuityIsSignaled) {
    Inference inference;
    inference.model.inputs[0].shape = opk::Shape(1, 2);
    inference.data.resize(2);
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    attrs.set("preEmphasis", 0.97);
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));

    opk::PcmRingBuffer ring(5);
    ASSERT_TRUE(ring.append(std::array<float, 5>{1.0f, 0.5f, 0.0f, -0.5f, 0.25f}));
    const auto first = ring.window(0, 2);
    const auto next = ring.window(2, 2);
    const auto gap = ring.window(3, 2);
    ASSERT_TRUE(first);
    ASSERT_TRUE(next);
    ASSERT_TRUE(gap);
    opk::op::OpChainContext ctx;
    ctx.inferenceInfo.audio.hopSampleCount = 2;
    ctx.pcmViews.emplace("pipelineAudioData", *first);
    ASSERT_TRUE(pre.process(ctx));
    const auto previousOutput = inference.data;

    ctx.pcmViews.insert_or_assign("pipelineAudioData", *gap);
    EXPECT_FALSE(pre.process(ctx));
    EXPECT_EQ(inference.data, previousOutput);

    // The failed gap must preserve both the expected position and the original predecessor.
    ctx.pcmViews.insert_or_assign("pipelineAudioData", *next);
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_NEAR(inference.data[0], -0.485f, 1e-6f);
    EXPECT_FLOAT_EQ(inference.data[1], -0.5f);

    // Start another stream at the previously rejected window.
    ctx.pcmViews.insert_or_assign("pipelineAudioData", *gap);
    ctx.inferenceInfo.audio.discontinuity = true;
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_FLOAT_EQ(inference.data[0], -0.5f);
    EXPECT_NEAR(inference.data[1], 0.735f, 1e-6f);
}

TEST(GenericAudioPreprocess, PrependsContextAndResetsAtDiscontinuity) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attrs;
    attrs.set("contextSampleCount", int64_t{1});
    ASSERT_TRUE(pre.configure(attrs));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 3u);
    opk::PcmRingBuffer ring(4);
    ASSERT_TRUE(ring.append(std::array<float, 3>{1, 2, 3}));
    opk::op::OpChainContext ctx;
    ctx.inferenceInfo.audio.hopSampleCount = 3;
    ctx.inferenceInfo.audio.discontinuity = true;
    const auto window4 = ring.latest(3);
    if (!window4.has_value())
        FAIL() << "Expected window4 to contain a value";
    ctx.pcmViews.emplace("pipelineAudioData", *window4);
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, (std::vector<float>{0, 1, 2, 3}));
    ASSERT_TRUE(ctx.inferenceInfo.audio.pcmRms);
    EXPECT_NEAR(*ctx.inferenceInfo.audio.pcmRms, std::sqrt(14.0 / 3), 1e-12);
    ASSERT_TRUE(ring.append(std::array<float, 3>{4, 5, 6}));
    const auto window5 = ring.latest(3);
    if (!window5.has_value())
        FAIL() << "Expected window5 to contain a value";
    ctx.pcmViews.insert_or_assign("pipelineAudioData", *window5);
    ctx.inferenceInfo.audio.discontinuity = false;
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, (std::vector<float>{3, 4, 5, 6}));
    ASSERT_TRUE(ctx.inferenceInfo.audio.pcmRms);
    EXPECT_NEAR(*ctx.inferenceInfo.audio.pcmRms, std::sqrt(77.0 / 3), 1e-12);
    EXPECT_FALSE(pre.process(ctx)); // Duplicate window must not advance model context.
    EXPECT_FALSE(ctx.inferenceInfo.audio.pcmRms);
    ctx.inferenceInfo.audio.discontinuity = true;
    ASSERT_TRUE(pre.process(ctx));
    EXPECT_EQ(inference.data, (std::vector<float>{0, 4, 5, 6}));
    ctx.inferenceInfo.audio.hopSampleCount = 2;
    EXPECT_FALSE(pre.process(ctx));
    attrs.set("contextSampleCount", int64_t{4});
    ASSERT_TRUE(pre.configure(attrs));
    EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    attrs.set("contextSampleCount", int64_t{-1});
    EXPECT_FALSE(pre.configure(attrs));
}

opk::AttributeMap logMelAttributes(const int64_t window = 384,
                                   const int64_t hop = 128,
                                   const char *normalization = "rolling") {
    auto logMel = std::make_shared<opk::AttributeMap>();
    logMel->set("windowSampleCount", window);
    logMel->set("frameHopSamples", hop);
    logMel->set("fftSize", int64_t{384});
    logMel->set("windowLengthSamples", int64_t{300});
    logMel->set("minFrequencyHz", 50.0);
    logMel->set("maxFrequencyHz", 7800.0);
    logMel->set("logOffset", 1e-7);
    logMel->set("layout", "time-major");
    auto norm = std::make_shared<opk::AttributeMap>();
    norm->set("kind", normalization);
    if (std::string_view(normalization) != "none")
        norm->set("epsilon", 1e-6);
    if (std::string_view(normalization) == "rolling")
        norm->set("historyFrames", int64_t{7});
    logMel->setObject("normalization", norm);
    opk::AttributeMap attributes;
    attributes.setObject("logMel", logMel);
    return attributes;
}

TEST(GenericAudioPreprocess, ValidatesLogMelConfigurationAndTensorAgreement) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    auto attributes = logMelAttributes();
    ASSERT_TRUE(pre.configure(attributes));
    EXPECT_FALSE(pre.bind(0, {&pre, &inference})); // PCM cannot consume log-mel attributes.
    inference.model.inputs[0].dataKind = opk::DataKind::AudioLogMel;
    for (const auto shape :
         {opk::Shape(1, 2, 24), opk::Shape(2, 1, 24), opk::Shape(24), opk::Shape(1, 1, 513)}) {
        inference.model.inputs[0].shape = shape;
        EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    }
    inference.model.inputs[0].shape = opk::Shape(1, 1, 24);
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 384u);
    attributes.set("contextSampleCount", int64_t{0});
    EXPECT_FALSE(pre.configure(attributes));
    for (const auto &invalid : {logMelAttributes(383),
                                logMelAttributes(960001),
                                logMelAttributes(384, 0),
                                logMelAttributes(384, 385),
                                logMelAttributes(384, 128, "other"),
                                logMelAttributes(512)})
        EXPECT_FALSE(pre.configure(invalid));
    attributes = logMelAttributes();
    attributes.getObject("logMel")->set("unexpected", true);
    EXPECT_FALSE(pre.configure(attributes));
    attributes.set("logMel", int64_t{1});
    EXPECT_FALSE(pre.configure(attributes));
    attributes = {};
    attributes.set("inputAudioTensorIndex", 0.0);
    EXPECT_FALSE(pre.configure(attributes));
    attributes = {};
    attributes.set("inputAudioSourceName", true);
    EXPECT_FALSE(pre.configure(attributes));
}

TEST(GenericAudioPreprocess, BuildsWindowLogMelAndPreservesSchedulerMetadata) {
    Inference inference;
    inference.model.inputs[0].dataKind = opk::DataKind::AudioLogMel;
    inference.model.inputs[0].shape = opk::Shape(1, 13, 24);
    inference.data.resize(size_t{13} * 24);
    opk::stdop::GenericAudioPreprocessOp pre;
    ASSERT_TRUE(pre.configure(logMelAttributes(2000, 128, "window")));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 2000u);
    opk::PcmRingBuffer ring(2000);
    std::vector<float> samples(2000);
    samples[192] = 1;
    ASSERT_TRUE(ring.append(samples));
    opk::op::OpChainContext context;
    context.pcmViews.emplace("pipelineAudioData", ring.view());
    context.inferenceInfo.audio.hopSampleCount = 128;
    context.inferenceInfo.audio.windowStartSample = 0;
    context.inferenceInfo.audio.windowEndSample = 2000;
    context.inferenceInfo.audio.windowStartTimestampNs = 123;
    context.inferenceInfo.audio.windowEndTimestampNs = 125000123;
    context.inferenceInfo.audio.discontinuity = true;
    ASSERT_TRUE(pre.process(context));
    EXPECT_TRUE(std::all_of(inference.data.begin(), inference.data.end(), [](const float value) {
        return std::isfinite(value);
    }));
    EXPECT_GT(inference.data[0], 1);
    EXPECT_EQ(context.inferenceInfo.audio.windowStartSample, 0u);
    EXPECT_EQ(context.inferenceInfo.audio.windowEndSample, 2000u);
    EXPECT_EQ(context.inferenceInfo.audio.windowStartTimestampNs, 123u);
    EXPECT_EQ(context.inferenceInfo.audio.windowEndTimestampNs, 125000123u);
    EXPECT_EQ(context.inferenceInfo.audio.hopSampleCount, 128u);
    EXPECT_TRUE(context.inferenceInfo.audio.discontinuity);
    ASSERT_TRUE(context.inferenceInfo.audio.pcmRms);
    EXPECT_NEAR(*context.inferenceInfo.audio.pcmRms, std::sqrt(1.0 / 2000), 1e-12);
}

TEST(GenericAudioPreprocess, RollingCadenceAndDiscontinuityControlHistory) {
    Inference inference;
    inference.model.inputs[0].dataKind = opk::DataKind::AudioLogMel;
    inference.model.inputs[0].shape = opk::Shape(1, 1, 24);
    inference.data.resize(24);
    opk::stdop::GenericAudioPreprocessOp pre;
    ASSERT_TRUE(pre.configure(logMelAttributes()));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    opk::PcmRingBuffer ring(512);
    std::vector<float> samples(512);
    samples[400] = 1;
    ASSERT_TRUE(ring.append(samples));
    opk::op::OpChainContext context;
    context.inferenceInfo.audio.hopSampleCount = 128;
    const auto first = ring.window(0, 384);
    const auto second = ring.window(128, 384);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    context.pcmViews.emplace("pipelineAudioData", *first);
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.data, std::vector<float>(24));
    EXPECT_FALSE(pre.process(context));
    context.pcmViews.insert_or_assign("pipelineAudioData", *second);
    context.inferenceInfo.audio.hopSampleCount = 384;
    EXPECT_FALSE(pre.process(context));
    context.inferenceInfo.audio.hopSampleCount = 128;
    ASSERT_TRUE(pre.process(context));
    const auto withHistory = inference.data;
    context.inferenceInfo.audio.discontinuity = true;
    ASSERT_TRUE(pre.process(context));
    EXPECT_NE(inference.data, withHistory);
    const auto afterReset = inference.data;
    ASSERT_TRUE(pre.configure(logMelAttributes()));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    context.inferenceInfo.audio.discontinuity = false;
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.data, afterReset);
}

TEST(GenericAudioPreprocess, RejectsNonfinitePcmWithoutWriting) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    ASSERT_TRUE(pre.configure({}));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    opk::PcmRingBuffer ring(4);
    ASSERT_TRUE(
        ring.append(std::array<float, 4>{0, 0, std::numeric_limits<float>::quiet_NaN(), 0}));
    opk::op::OpChainContext context;
    context.pcmViews.emplace("pipelineAudioData", ring.view());
    EXPECT_FALSE(pre.process(context));
    EXPECT_EQ(inference.data, std::vector<float>(4));
}

TEST(GenericAudioPreprocess, CopiesPcmToUnalignedStorageWithAndWithoutContext) {
    for (const int64_t contextCount : {0, 1}) {
        Inference inference;
        std::array<uint8_t, 4 * sizeof(float) + 2> storage;
        storage.fill(0xAB);
        inference.destinationOverride = storage.data() + 1;
        opk::stdop::GenericAudioPreprocessOp pre;
        opk::AttributeMap attributes;
        attributes.set("contextSampleCount", contextCount);
        ASSERT_TRUE(pre.configure(attributes));
        ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
        opk::PcmRingBuffer pcm(4);
        ASSERT_TRUE(pcm.append(std::array<float, 4>{1, 2, 3, 4}));
        const auto window = pcm.latest(pre.getRequiredAudioSamples());
        ASSERT_TRUE(window);
        opk::op::OpChainContext context;
        context.pcmViews.emplace("pipelineAudioData", *window);
        context.inferenceInfo.audio.hopSampleCount = contextCount ? 3 : 2;
        ASSERT_TRUE(pre.process(context));
        std::array<float, 4> output;
        std::memcpy(output.data(), storage.data() + 1, sizeof(output));
        EXPECT_EQ(
            output,
            (contextCount ? std::array<float, 4>{0, 2, 3, 4} : std::array<float, 4>{1, 2, 3, 4}));
        EXPECT_EQ(storage.front(), 0xAB);
        EXPECT_EQ(storage.back(), 0xAB);
    }
}

TEST(GenericAudioPreprocess, FailedPcmProcessingPreservesContextUntilSuccessfulReset) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attributes;
    attributes.set("contextSampleCount", int64_t{1});
    ASSERT_TRUE(pre.configure(attributes));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    opk::PcmRingBuffer pcm(6);
    ASSERT_TRUE(pcm.append(std::array<float, 6>{1, 2, 3, 4, 5, 6}));
    const auto first = pcm.window(0, 3);
    const auto second = pcm.window(3, 3);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    opk::op::OpChainContext context;
    context.pcmViews.emplace("pipelineAudioData", *first);
    context.inferenceInfo.audio.hopSampleCount = 3;
    ASSERT_TRUE(pre.process(context));
    const auto initialOutput = inference.data;
    context.pcmViews.insert_or_assign("pipelineAudioData", *second);
    context.inferenceInfo.audio.discontinuity = true;
    inference.missing = true;
    EXPECT_FALSE(pre.process(context));
    EXPECT_FALSE(context.inferenceInfo.audio.pcmRms);
    inference.missing = false;
    context.inferenceInfo.audio.hopSampleCount = 2;
    EXPECT_FALSE(pre.process(context));
    EXPECT_FALSE(context.inferenceInfo.audio.pcmRms);
    context.inferenceInfo.audio.hopSampleCount = 3;
    opk::PcmRingBuffer invalid(3);
    ASSERT_TRUE(invalid.append(std::array<float, 3>{1, std::numeric_limits<float>::infinity(), 2}));
    context.pcmViews.insert_or_assign("pipelineAudioData", invalid.view());
    EXPECT_FALSE(pre.process(context));
    EXPECT_FALSE(context.inferenceInfo.audio.pcmRms);
    EXPECT_EQ(inference.data, initialOutput);
    context.pcmViews.insert_or_assign("pipelineAudioData", *second);
    context.inferenceInfo.audio.discontinuity = false;
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.data, (std::vector<float>{3, 4, 5, 6}));
    context.inferenceInfo.audio.discontinuity = true;
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.data, (std::vector<float>{0, 4, 5, 6}));
}

TEST(GenericAudioPreprocess, RebindReselectsInputAndResetsContextAfterSuccessOrFailure) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::AttributeMap attributes;
    attributes.set("contextSampleCount", int64_t{1});
    ASSERT_TRUE(pre.configure(attributes));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    opk::PcmRingBuffer pcm(3);
    ASSERT_TRUE(pcm.append(std::array<float, 3>{1, 2, 3}));
    opk::op::OpChainContext context;
    context.pcmViews.emplace("pipelineAudioData", pcm.view());
    context.inferenceInfo.audio.hopSampleCount = 3;
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.lastTensorIndex, 0u);
    const auto output = inference.data;
    EXPECT_FALSE(pre.bind(0, {}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 0u);
    EXPECT_FALSE(pre.process(context));
    EXPECT_EQ(inference.data, output);
    inference.model.inputs.push_back(inference.model.inputs[0]);
    inference.model.inputs[0].dataKind = opk::DataKind::RawTensorData;
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.lastTensorIndex, 1u);
    EXPECT_EQ(inference.data, output);
    inference.model.inputs[1].shape = opk::Shape(2, 4);
    EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 0u);
    EXPECT_FALSE(pre.process(context));
    inference.model.inputs[1].shape = opk::Shape(1, 4);
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.data, output);
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.data, output);
}

TEST(GenericAudioPreprocess, InvalidReconfigurationDisablesExecutionUntilValidConfiguration) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::PcmRingBuffer pcm(4);
    ASSERT_TRUE(pcm.append(std::array<float, 4>{1, 2, 3, 4}));
    opk::op::OpChainContext context;
    context.pcmViews.emplace("pipelineAudioData", pcm.view());
    for (const auto *const name :
         {"inputAudioSourceName", "inputAudioTensorIndex", "contextSampleCount", "logMel"}) {
        ASSERT_TRUE(pre.configure({}));
        ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
        ASSERT_TRUE(pre.process(context));
        const auto output = inference.data;
        opk::AttributeMap invalid;
        invalid.set(name, true);
        EXPECT_FALSE(pre.configure(invalid));
        EXPECT_EQ(pre.getRequiredAudioSamples(), 0u);
        EXPECT_FALSE(pre.process(context));
        EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
        EXPECT_EQ(inference.data, output);
    }
    ASSERT_TRUE(pre.configure({}));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    ASSERT_TRUE(pre.process(context));
    EXPECT_EQ(inference.data, (std::vector<float>{1, 2, 3, 4}));
}

TEST(GenericAudioPreprocess, ReconfigurationSwitchesBetweenLogMelAndPcm) {
    Inference inference;
    opk::stdop::GenericAudioPreprocessOp pre;
    opk::PcmRingBuffer pcm(384);
    ASSERT_TRUE(pcm.append(std::vector<float>(384, 0.25f)));
    opk::op::OpChainContext context;
    context.inferenceInfo.audio.hopSampleCount = 128;
    for (const bool logMel : {true, false, true}) {
        ASSERT_TRUE(pre.configure(logMel ? logMelAttributes() : opk::AttributeMap{}));
        EXPECT_EQ(pre.getRequiredAudioSamples(), 0u);
        EXPECT_FALSE(pre.process(context));
        auto &input = inference.model.inputs[0];
        input.dataKind = logMel ? opk::DataKind::AudioLogMel : opk::DataKind::AudioPcm;
        input.shape = logMel ? opk::Shape(1, 1, 24) : opk::Shape(4);
        inference.data.assign(logMel ? 24 : 4, 17.0f);
        ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
        EXPECT_EQ(pre.getRequiredAudioSamples(), logMel ? 384u : 4u);
        const auto window = pcm.latest(pre.getRequiredAudioSamples());
        ASSERT_TRUE(window);
        context.pcmViews.insert_or_assign("pipelineAudioData", *window);
        ASSERT_TRUE(pre.process(context));
        if (logMel)
            EXPECT_TRUE(std::all_of(inference.data.begin(),
                                    inference.data.end(),
                                    [](const float value) { return std::isfinite(value); }));
        else
            EXPECT_EQ(inference.data, std::vector<float>(4, 0.25f));
    }
}
TEST(GenericAudioPreprocess, ValidatesExplicitFrontendParametersAndNormalizationFields) {
    opk::stdop::GenericAudioPreprocessOp pre;
    for (const auto *const name : {"windowSampleCount",
                                   "fftSize",
                                   "windowLengthSamples",
                                   "frameHopSamples",
                                   "minFrequencyHz",
                                   "maxFrequencyHz",
                                   "logOffset",
                                   "layout",
                                   "normalization"}) {
        auto attributes = logMelAttributes();
        attributes.getObject("logMel")->raw().erase(name);
        EXPECT_FALSE(pre.configure(attributes)) << name;
        attributes = logMelAttributes();
        attributes.getObject("logMel")->set(name, true);
        EXPECT_FALSE(pre.configure(attributes)) << name;
    }
    for (const auto *const name :
         {"windowSampleCount", "fftSize", "windowLengthSamples", "frameHopSamples"}) {
        auto attributes = logMelAttributes();
        attributes.getObject("logMel")->set(name, 384.0);
        EXPECT_FALSE(pre.configure(attributes)) << name;
    }
    for (const double offset : {0.0, -1.0, 1e-100, std::numeric_limits<double>::infinity()}) {
        auto attributes = logMelAttributes();
        attributes.getObject("logMel")->set("logOffset", offset);
        EXPECT_FALSE(pre.configure(attributes));
    }
    auto attributes = logMelAttributes();
    attributes.getObject("logMel")->set("layout", "other");
    EXPECT_FALSE(pre.configure(attributes));
    for (const auto *const mode : {"none", "window", "rolling"}) {
        attributes = logMelAttributes(384, 160, mode);
        ASSERT_TRUE(pre.configure(attributes));
        auto norm = attributes.getObject("logMel")->getObject("normalization");
        norm->set("extra", int64_t{1});
        EXPECT_FALSE(pre.configure(attributes));
        norm->raw().erase("extra");
        if (std::string_view(mode) == "none") {
            norm->set("epsilon", 1e-6);
        } else {
            norm->raw().erase("epsilon");
        }
        EXPECT_FALSE(pre.configure(attributes));
    }
    attributes = logMelAttributes(384, 128, "window");
    attributes.getObject("logMel")->getObject("normalization")->set("historyFrames", int64_t{7});
    EXPECT_FALSE(pre.configure(attributes));
    attributes = logMelAttributes();
    attributes.getObject("logMel")->getObject("normalization")->set("historyFrames", 7.0);
    EXPECT_FALSE(pre.configure(attributes));
}

TEST(GenericAudioPreprocess, BindsGenericMelMajorTensorAndPreservesRawFeatureOrder) {
    auto attributes = logMelAttributes(1024, 80, "none");
    auto frontend = attributes.getObject("logMel");
    frontend->set("fftSize", int64_t{256});
    frontend->set("windowLengthSamples", int64_t{201});
    frontend->set("minFrequencyHz", 80.0);
    frontend->set("maxFrequencyHz", 7600.0);
    frontend->set("logOffset", 1e-5);
    Inference inference;
    inference.model.inputs[0].dataKind = opk::DataKind::AudioLogMel;
    inference.model.inputs[0].shape = opk::Shape(1, 10, 23);
    inference.data.resize(230);
    opk::stdop::GenericAudioPreprocessOp pre;
    ASSERT_TRUE(pre.configure(attributes));
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    EXPECT_EQ(pre.getRequiredAudioSamples(), 1024u);
    std::vector<float> samples(1024);
    samples[128] = 1;
    opk::PcmRingBuffer pcm(1024);
    ASSERT_TRUE(pcm.append(samples));
    opk::op::OpChainContext context;
    context.pcmViews.emplace("pipelineAudioData", pcm.view());
    context.inferenceInfo.audio.hopSampleCount = 160;
    ASSERT_TRUE(pre.process(context));
    const auto timeMajor = inference.data;
    frontend->set("layout", "mel-major");
    ASSERT_TRUE(pre.configure(attributes));
    EXPECT_FALSE(pre.bind(0, {&pre, &inference}));
    inference.model.inputs[0].shape = opk::Shape(1, 23, 10);
    ASSERT_TRUE(pre.bind(0, {&pre, &inference}));
    ASSERT_TRUE(pre.process(context));
    for (size_t frame = 0; frame < 10; ++frame) {
        for (size_t bin = 0; bin < 23; ++bin)
            EXPECT_EQ(inference.data[bin * 10 + frame], timeMajor[frame * 23 + bin]);
    }
}
TEST(GenericAudioPreprocess, ConfiguresCenteredMagnitudePrefixAndRejectsInvalidOptions) {
    opk::stdop::GenericAudioPreprocessOp pre;
    auto attributes = logMelAttributes(15680, 160, "none");
    const auto frontend = attributes.getObject("logMel");
    frontend->set("fftSize", int64_t{512});
    frontend->set("windowLengthSamples", int64_t{400});
    frontend->set("spectrum", "magnitude");
    frontend->set("centerPadding", "reflect");
    frontend->set("frameCount", int64_t{96});
    ASSERT_TRUE(pre.configure(attributes));
    for (const auto *const name : {"spectrum", "centerPadding", "frameCount"}) {
        auto invalid = attributes.cloneDeep();
        invalid.getObject("logMel")->set(name, true);
        EXPECT_FALSE(pre.configure(invalid));
    }
    frontend->set("frameCount", int64_t{100});
    EXPECT_FALSE(pre.configure(attributes));
    frontend->set("frameCount", int64_t{0});
    EXPECT_FALSE(pre.configure(attributes));
}

} // namespace
