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
#include "NemotronCacheUpdateOp.h"
#include "NemotronProbabilityTrimOp.h"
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
    mutable std::vector<float> cacheValues;
    bool failCacheResize = false;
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
    uint8_t *getTensorDataAddress(size_t index) const override {
        return reinterpret_cast<uint8_t *>(index == 0 ? values.data() : cacheValues.data());
    }
    opk::Result<void> resizeInputTensor(const size_t index, const opk::Shape &shape) override {
        if (index == 1 && failCacheResize) return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cache resize failure"));
        if (failResize) return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Resize failure"));
        model.inputs[index].shape = shape;
        (index == 0 ? values : cacheValues).assign(shape.getFullValueCount(), -1);
        return {};
    }
    opk::Result<void> setOwnedInputStorage(const size_t index) override {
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
class CacheCycle : public FeaturePreprocess {
  protected:
    opk::stdop::NemotronCacheUpdateOp update;
    std::vector<float> outputEmbeddings;
    std::vector<float> outputProbabilities;
    std::vector<float> frameProbabilities;
    opk::stdop::NemotronProbabilityTrimOp trim;
    opk::AttributeMap cacheAttributes;
    void SetUp() override {
        FeaturePreprocess::SetUp();
        auto input = step.model.inputs[0];
        input.shape = opk::Shape(1, 0, 512);
        step.model.inputs.push_back(input);
        cacheAttributes.set("fifoLength", int64_t{4});
        cacheAttributes.set("updatePeriod", int64_t{3});
        cacheAttributes.set("speakerCacheLength", int64_t{24});
        cacheAttributes.setArray("silenceEmbedding", opk::AttributeValue::Array(512, opk::AttributeValue(-1.0f)));
        ASSERT_TRUE(update.configure(cacheAttributes));
        ASSERT_TRUE(op.bind(0, {&op, &step, &update}));
        ASSERT_TRUE(update.bind(2, {&op, &step, &update}));
        ASSERT_TRUE(trim.configure({}));
        ASSERT_TRUE(trim.bind(3, {&op, &step, &update, &trim}));
    }
    void outputs() {
        const auto info = *update.preparedStep();
        const size_t start = op.preparedWindow()->startFrame / 8;
        outputEmbeddings.resize(info.inputEmbeddingFrames * 512);
        for (size_t i = 0; i < info.inputEmbeddingFrames; ++i)
            std::fill_n(outputEmbeddings.begin() + i * 512, 512, static_cast<float>(start + i));
        outputProbabilities.assign((info.cachedFrames + info.inputEmbeddingFrames) * 8, 0.01f);
        frameProbabilities.resize((info.cachedFrames + info.inputEmbeddingFrames) * 8 * 8);
        for (size_t i = 0; i < frameProbabilities.size(); ++i) frameProbabilities[i] = static_cast<float>(i);
        context.inferenceOutputTensorCount = 3;
        context.inferenceOutputTensors[1] = opk::TensorView(frameProbabilities.data(), frameProbabilities.size() * sizeof(float),
            opk::Shape(1, static_cast<int>((info.cachedFrames + info.inputEmbeddingFrames) * 8), 8), opk::Dtype::Float32, 1, 0);
        context.inferenceOutputTensors[0] = opk::TensorView(outputEmbeddings.data(), outputEmbeddings.size() * sizeof(float),
            opk::Shape(1, static_cast<int>(info.inputEmbeddingFrames), 512), opk::Dtype::Float32, 1, 0);
        context.inferenceOutputTensors[2] = opk::TensorView(outputProbabilities.data(), outputProbabilities.size() * sizeof(float),
            opk::Shape(1, static_cast<int>(info.cachedFrames + info.inputEmbeddingFrames), 8), opk::Dtype::Float32, 1, 0);
    }
};

TEST_F(CacheCycle, SuppliesPreviousCacheExcludesLookaheadAndRetainsPartialFinalEmbedding) {
    feed(0, 100, true);
    ASSERT_TRUE(op.process(context));
    size_t rows = 0;
    for (const size_t start : {0, 24, 48, 72, 96}) {
        if (start == 72) op.finishInput();
        ASSERT_TRUE(op.drainOutput(context));
        EXPECT_EQ(step.model.inputs[1].shape, opk::Shape(1, static_cast<int>(rows), 512));
        EXPECT_EQ(update.preparedStep()->cachedFrames, rows);
        ASSERT_EQ(step.cacheValues.size(), rows * 512);
        for (size_t i = 0; i < rows; ++i) EXPECT_EQ(step.cacheValues[i * 512], i);
        outputs();
        const auto *const output = context.inferenceOutputTensors[0].getData();
        ASSERT_TRUE(update.process(context));
        rows += start == 96 ? 1 : 3;
        EXPECT_EQ(update.cachedFrames(), rows);
        EXPECT_EQ(update.preparedStep()->cachedFrames, rows - (start == 96 ? 1 : 3));
        EXPECT_EQ(context.inferenceOutputTensorCount, 3u);
        EXPECT_EQ(context.inferenceOutputTensors[0].getData(), output);
        EXPECT_FALSE(update.process(context)); // Cannot accidentally append the same result twice.
    }
    EXPECT_EQ(rows, 13u);
}

TEST_F(CacheCycle, ResetDiscardsPendingInferenceAndClearsBackendCacheOnNextPreparation) {
    feed(0, 64, true);
    ASSERT_TRUE(op.process(context));
    ASSERT_TRUE(op.drainOutput(context));
    outputs();
    ASSERT_TRUE(update.process(context));
    ASSERT_TRUE(op.drainOutput(context));
    EXPECT_EQ(step.model.inputs[1].shape, opk::Shape(1, 3, 512));
    EXPECT_FALSE(op.drainOutput(context)); // A second preparation cannot skip the previous update.
    op.resetStream();
    EXPECT_EQ(update.cachedFrames(), 0u);
    EXPECT_FALSE(update.preparedStep());
    feed(100, 32, true);
    ASSERT_TRUE(op.process(context));
    ASSERT_TRUE(op.drainOutput(context));
    EXPECT_EQ(step.model.inputs[1].shape, opk::Shape(1, 0, 512));
    EXPECT_TRUE(step.cacheValues.empty());
    outputs();
    ASSERT_TRUE(update.process(context));
    EXPECT_EQ(update.cachedFrames(), 3u);
}

TEST_F(CacheCycle, CacheResizeAndMalformedOutputFailuresCanBeRetried) {
    feed(0, 64, true);
    ASSERT_TRUE(op.process(context));
    step.failCacheResize = true;
    EXPECT_FALSE(op.drainOutput(context));
    EXPECT_FALSE(update.preparedStep());
    step.failCacheResize = false;
    ASSERT_TRUE(op.drainOutput(context));
    EXPECT_EQ(op.preparedWindow()->startFrame, 0u);
    outputs();
    context.inferenceOutputTensors[2] = {};
    EXPECT_FALSE(update.process(context));
    EXPECT_EQ(update.cachedFrames(), 0u);
    EXPECT_FALSE(op.drainOutput(context));
    outputs();
    ASSERT_TRUE(update.process(context));
    ASSERT_TRUE(op.drainOutput(context));
    EXPECT_EQ(op.preparedWindow()->startFrame, 24u);
}

TEST_F(CacheCycle, RejectsInvalidConfigurationAndMissingOrConflictingWiring) {
    EXPECT_FALSE(op.bind(0, {&op, &step}));
    EXPECT_FALSE(update.bind(1, {&step, &update}));
    cacheAttributes.setArray("silenceEmbedding", opk::AttributeValue::Array(511, opk::AttributeValue(0.0f)));
    EXPECT_FALSE(update.configure(cacheAttributes));
    EXPECT_FALSE(update.bind(2, {&op, &step, &update}));
    cacheAttributes.setArray("silenceEmbedding", opk::AttributeValue::Array(512, opk::AttributeValue(-1.0f)));
    ASSERT_TRUE(update.configure(cacheAttributes));
    opk::TensorFeedback feedback;
    feedback.toInputTensorIndex = 1;
    step.model.tensorFeedbacks.push_back(feedback);
    EXPECT_FALSE(update.bind(2, {&op, &step, &update}));
    step.model.tensorFeedbacks.clear();
    step.model.inputs[1].shape = opk::Shape(1, 0, 128);
    EXPECT_FALSE(update.bind(2, {&op, &step, &update}));
}
TEST_F(CacheCycle, ProbabilityTrimUsesOldCacheLengthAndRemovesLookaheadAndPaddingWithoutCopy) {
    feed(0, 52, true);
    ASSERT_TRUE(op.process(context));
    op.finishInput();
    for (const size_t valid : {24, 24, 4}) {
        ASSERT_TRUE(op.drainOutput(context));
        outputs();
        const size_t oldCache = update.preparedStep()->cachedFrames;
        const auto original = context.inferenceOutputTensors;
        EXPECT_FALSE(trim.process(context)); // Update must precede trimming.
        ASSERT_TRUE(update.process(context));
        ASSERT_NE(oldCache, update.cachedFrames());
        ASSERT_TRUE(trim.process(context));
        const auto &selected = context.inferenceOutputTensors[1];
        EXPECT_EQ(selected.getShape(), opk::Shape(1, static_cast<int>(valid), 8));
        EXPECT_EQ(selected.getData(), original[1].getData() + oldCache * 64 * sizeof(float));
        EXPECT_EQ(selected.getByteCount(), valid * 8 * sizeof(float));
        EXPECT_EQ(selected.get(0), oldCache * 64);
        EXPECT_EQ(selected.get(valid * 8 - 1), oldCache * 64 + valid * 8 - 1);
        EXPECT_EQ(context.inferenceOutputTensorCount, 3u);
        EXPECT_EQ(context.inferenceOutputTensors[0].getData(), original[0].getData());
        EXPECT_EQ(context.inferenceOutputTensors[2].getData(), original[2].getData());
        EXPECT_EQ(context.audioFrontendFrameCount, valid);
    }
    op.resetStream();
    EXPECT_FALSE(trim.process(context));
}

TEST_F(CacheCycle, ProbabilityTrimRejectsInvalidBindingMetadataAndTensorWithoutChangingView) {
    opk::stdop::NemotronProbabilityTrimOp invalid;
    EXPECT_FALSE(invalid.bind(0, {&invalid}));
    EXPECT_FALSE(invalid.bind(1, {&op, &invalid}));
    opk::AttributeMap attrs;
    attrs.set("unexpected", true);
    EXPECT_FALSE(invalid.configure(attrs));
    opk::AttributeMap logging;
    logging.set("log", int64_t{1});
    EXPECT_FALSE(invalid.configure(logging));
    logging.set("log", true);
    EXPECT_TRUE(invalid.configure(logging));
    logging.set("log", false);
    EXPECT_TRUE(invalid.configure(logging));
    feed(0, 32, true);
    ASSERT_TRUE(op.process(context));
    ASSERT_TRUE(op.drainOutput(context));
    outputs();
    ASSERT_TRUE(update.process(context));
    const auto original = context.inferenceOutputTensors[1];
    context.audioFrontendFrameCount = 23;
    EXPECT_FALSE(trim.process(context));
    EXPECT_EQ(context.inferenceOutputTensors[1].getData(), original.getData());
    context.audioFrontendFrameCount = 24;
    context.inferenceOutputTensors[1] = opk::TensorView(frameProbabilities.data(), sizeof(float),
        original.getShape(), opk::Dtype::Float32, 1, 0);
    EXPECT_FALSE(trim.process(context));
    context.inferenceOutputTensors[1] = original;
    ASSERT_TRUE(trim.process(context));
}
} // namespace
