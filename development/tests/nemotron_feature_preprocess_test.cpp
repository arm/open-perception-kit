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

#include "NemotronFeaturePreprocessOp.h"
#include <gtest/gtest.h>
#include <algorithm>

namespace {
using opk::op::OpSignal;
using opk::stdop::NemotronFeaturePreprocessOp;

class Step : public opk::op::Op, public opk::op::OpInterfaceInference,
             public opk::op::OpInterfaceResizableInput, public opk::op::OpInterfaceSharedInput {
  public:
    opk::Model model;
    mutable std::vector<float> values;
    bool failResize = false;
    bool failOwned = false;
    size_t ownedCalls = 0;
    Step() {
        opk::ModelInput input;
        input.dataKind = opk::DataKind::RawTensorData;
        input.shape = opk::Shape(1, 104, 128);
        model.inputs.push_back(input);
        model.name = "step";
    }
    opk::Result<void> configure(const opk::AttributeMap &) override { return {}; }
    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override { return {}; }
    opk::Result<OpSignal> process(opk::op::OpChainContext &) override { return OpSignal::Continue; }
    const opk::Model &getModel() const override { return model; }
    uint8_t *getTensorDataAddress(size_t) const override { return reinterpret_cast<uint8_t *>(values.data()); }
    opk::Result<void> resizeInputTensor(const size_t index, const opk::Shape &shape) override {
        EXPECT_EQ(index, 0u);
        if (failResize) return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Resize failure"));
        model.inputs[0].shape = shape;
        values.assign(shape.getFullValueCount(), -1);
        return {};
    }
    opk::Result<void> setOwnedInputStorage(const size_t index) override {
        EXPECT_EQ(index, 0u);
        ++ownedCalls;
        if (failOwned) return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Ownership failure"));
        return {};
    }
    opk::Result<void> setSharedInputStorage(const size_t, const std::span<uint8_t>, std::shared_ptr<void>) override { return {}; }
};

class FeaturePreprocess : public testing::Test {
  protected:
    Step step;
    NemotronFeaturePreprocessOp op;
    opk::op::OpChainContext context;
    std::vector<float> input;
    opk::AttributeMap attributes;
    void SetUp() override {
        attributes.set("chunkFrames", int64_t{24});
        attributes.set("rightContextFrames", int64_t{8});
        attributes.set("maxInputFrames", int64_t{100});
        ASSERT_TRUE(op.configure(attributes));
        ASSERT_TRUE(op.bind(0, {&op, &step}));
    }
    void feed(const size_t start, const size_t frames, const bool discontinuity = false) {
        input.resize(frames * 128);
        for (size_t f = 0; f < frames; ++f)
            std::fill_n(input.begin() + f * 128, 128, static_cast<float>(start + f));
        context.inferenceOutputTensorCount = 1;
        context.inferenceOutputTensors[0] = opk::TensorView(input.data(), input.size() * sizeof(float),
            opk::Shape(1, static_cast<int>(frames), 128), opk::Dtype::Float32, 1, 0);
        context.audioFrontendFrameCount = frames;
        auto &audio = context.inferenceInfo.audio;
        audio.sampleRateHz = 16000;
        audio.windowStartSample = start * 160;
        audio.windowEndSample = (start + frames) * 160;
        audio.windowStartTimestampNs = 123 + start * 10000000;
        audio.discontinuity = discontinuity;
        audio.sessionId = "session";
        context.inferenceInfo.inferElementId = "infer";
    }
    void checkWindow(const size_t start, const size_t valid, const size_t lookahead, const size_t padded) {
        ASSERT_TRUE(op.hasReadyOutput());
        // The downstream inference may replace all transient metadata between drains.
        context.inferenceInfo = {};
        ASSERT_TRUE(op.drainOutput(context));
        EXPECT_EQ(step.model.inputs[0].shape, opk::Shape(1, static_cast<int>(padded), 128));
        for (size_t f = 0; f < padded; ++f)
            for (size_t k = 0; k < 128; ++k)
                EXPECT_EQ(step.values[f * 128 + k], f < valid + lookahead ? static_cast<float>(start + f) : 0);
        EXPECT_EQ(op.preparedWindow()->validFrameCount, valid);
        EXPECT_EQ(op.preparedWindow()->lookaheadFrameCount, lookahead);
        EXPECT_EQ(context.inferenceInfo.audio.windowStartSample, start * 160);
        EXPECT_EQ(context.inferenceInfo.audio.windowEndSample, (start + valid) * 160);
        EXPECT_EQ(context.inferenceInfo.audio.windowStartTimestampNs, 123 + start * 10000000);
        EXPECT_EQ(context.inferenceInfo.audio.windowEndTimestampNs, 123 + (start + valid) * 10000000);
        EXPECT_EQ(context.inferenceInfo.audio.sessionId, "session");
        EXPECT_EQ(context.inferenceInfo.inferElementId, "infer");
        EXPECT_EQ(context.inferenceInfo.modelName, "step");
        EXPECT_EQ(context.audioFrontendFrameCount, valid);
    }
};

TEST_F(FeaturePreprocess, OwnsInputAndDrainsLookaheadAndPaddedTail) {
    feed(0, 100, true);
    ASSERT_TRUE(op.process(context));
    std::fill(input.begin(), input.end(), -99);
    checkWindow(0, 24, 8, 32);
    EXPECT_TRUE(context.inferenceInfo.audio.discontinuity);
    checkWindow(24, 24, 8, 32);
    EXPECT_FALSE(context.inferenceInfo.audio.discontinuity);
    checkWindow(48, 24, 8, 32);
    EXPECT_FALSE(op.hasReadyOutput());
    op.finishInput();
    checkWindow(72, 24, 4, 32);
    checkWindow(96, 4, 0, 8);
    EXPECT_FALSE(op.hasReadyOutput());
    EXPECT_EQ(step.ownedCalls, 5u);
    op.finishInput();
    EXPECT_FALSE(op.hasReadyOutput());
    feed(100, 1);
    EXPECT_FALSE(op.process(context));
}

TEST_F(FeaturePreprocess, ResetAndDiscontinuityDiscardPendingFeatures) {
    feed(0, 7);
    ASSERT_TRUE(op.process(context));
    op.resetStream();
    feed(40, 1);
    ASSERT_TRUE(op.process(context));
    feed(50, 3, true);
    ASSERT_TRUE(op.process(context));
    op.finishInput();
    checkWindow(50, 3, 0, 8);
    EXPECT_TRUE(context.inferenceInfo.audio.discontinuity);
}

TEST_F(FeaturePreprocess, RejectsGapsOverlapAndInvalidFeaturesWithoutAppending) {
    feed(0, 16);
    ASSERT_TRUE(op.process(context));
    for (const size_t start : {15, 17}) {
        feed(start, 16);
        EXPECT_FALSE(op.process(context));
    }
    feed(16, 16);
    context.audioFrontendFrameCount = 15;
    EXPECT_FALSE(op.process(context));
    feed(16, 101);
    EXPECT_FALSE(op.process(context));
    feed(16, 16);
    ASSERT_TRUE(op.process(context));
    checkWindow(0, 24, 8, 32);
}

TEST_F(FeaturePreprocess, BackendErrorsLeaveWindowReadyForRetry) {
    feed(0, 32);
    ASSERT_TRUE(op.process(context));
    step.failResize = true;
    EXPECT_FALSE(op.drainOutput(context));
    EXPECT_TRUE(op.hasReadyOutput());
    step.failResize = false;
    step.failOwned = true;
    EXPECT_FALSE(op.drainOutput(context));
    EXPECT_TRUE(op.hasReadyOutput());
    step.failOwned = false;
    checkWindow(0, 24, 8, 32);
}

TEST_F(FeaturePreprocess, RecoversTimestampAnchorFromLaterDelivery) {
    feed(0, 16);
    context.inferenceInfo.audio.windowStartTimestampNs.reset();
    ASSERT_TRUE(op.process(context));
    feed(16, 16);
    ASSERT_TRUE(op.process(context));
    checkWindow(0, 24, 8, 32);
    op.resetStream();
    feed(50, 1);
    context.inferenceInfo.audio.windowStartTimestampNs.reset();
    ASSERT_TRUE(op.process(context));
    op.finishInput();
    ASSERT_TRUE(op.drainOutput(context));
    EXPECT_FALSE(context.inferenceInfo.audio.windowStartTimestampNs);
    EXPECT_FALSE(context.inferenceInfo.audio.windowEndTimestampNs);
}

TEST_F(FeaturePreprocess, ValidatesConfigurationAndBinding) {
    attributes.set("chunkFrames", int64_t{23});
    EXPECT_FALSE(op.configure(attributes));
    EXPECT_FALSE(op.bind(0, {&op, &step}));
    attributes.set("chunkFrames", int64_t{24});
    ASSERT_TRUE(op.configure(attributes));
    EXPECT_FALSE(op.bind(0, {&op}));
    EXPECT_FALSE(op.bind(0, {&op, &op}));
    step.model.inputs[0].shape = opk::Shape(1, 8, 512);
    EXPECT_FALSE(op.bind(0, {&op, &step}));
}
} // namespace
