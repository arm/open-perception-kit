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

#include "NemotronAudioPreprocessOp.h"

#include <array>
#include <vector>
#include <gtest/gtest.h>

namespace {
using opk::stdop::NemotronAudioPreprocessOp;
using opk::op::OpSignal;

class Frontend : public opk::op::Op, public opk::op::OpInterfaceInference,
                 public opk::op::OpInterfaceSharedInput {
  public:
    opk::Model model;
    std::vector<float> data;
    uint8_t *overrideData = nullptr;
    bool failOwned = false;
    size_t ownedCalls = 0;
    explicit Frontend(const int samples = 832) : data(samples, 9.0f) {
        opk::ModelInput input;
        input.dataKind = opk::DataKind::AudioPcm;
        input.shape = opk::Shape(1, samples);
        model.inputs.push_back(input);
        model.name = "frontend";
    }
    opk::Result<void> configure(const opk::AttributeMap &) override { return {}; }
    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override { return {}; }
    opk::Result<OpSignal> process(opk::op::OpChainContext &) override { return OpSignal::Continue; }
    const opk::Model &getModel() const override { return model; }
    uint8_t *getTensorDataAddress(size_t) const override {
        return overrideData ? overrideData : reinterpret_cast<uint8_t *>(const_cast<float *>(data.data()));
    }
    opk::Result<void> setSharedInputStorage(size_t, std::span<uint8_t>, std::shared_ptr<void>) override {
        return {};
    }
    opk::Result<void> setOwnedInputStorage(size_t) override {
        ++ownedCalls;
        if (failOwned)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Test ownership failure"));
        return {};
    }
};

void deliver(opk::op::OpChainContext &ctx, const opk::PcmRingBuffer::View &pcm,
             const size_t hop, const bool discontinuity = false) {
    ctx.pcmViews.insert_or_assign("pipelineAudioData", pcm);
    ctx.inferenceInfo.audio.hopSampleCount = hop;
    ctx.inferenceInfo.audio.discontinuity = discontinuity;
    ctx.inferenceInfo.audio.windowStartSample = pcm.beginPosition();
    ctx.inferenceInfo.audio.windowEndSample = pcm.endPosition();
    ctx.inferenceInfo.audio.windowStartTimestampNs = 1000 + pcm.beginPosition() * 62500;
    ctx.inferenceInfo.audio.windowEndTimestampNs = 1000 + pcm.endPosition() * 62500;
}

TEST(NemotronAudioPreprocess, BuffersThenPreparesWindowAndEosWithCorrectMetadata) {
    Frontend frontend;
    NemotronAudioPreprocessOp op;
    ASSERT_TRUE(op.configure({}));
    ASSERT_TRUE(op.bind(0, {&op, &frontend}));
    EXPECT_EQ(op.getRequiredAudioSamples(), 320u);
    opk::PcmRingBuffer source(640);
    std::vector<float> samples(640, 1.0f);
    ASSERT_TRUE(source.append(samples));
    opk::op::OpChainContext ctx;
    deliver(ctx, *source.window(0, 320), 320, true);
    const auto waiting = op.process(ctx);
    ASSERT_TRUE(waiting);
    EXPECT_EQ(*waiting, OpSignal::AbortChain);
    EXPECT_FALSE(ctx.audioFrontendFrameCount);
    EXPECT_EQ(frontend.data, std::vector<float>(832, 9.0f));
    deliver(ctx, *source.window(320, 320), 320);
    const auto ready = op.process(ctx);
    ASSERT_TRUE(ready);
    EXPECT_EQ(*ready, OpSignal::Continue);
    EXPECT_EQ(ctx.audioFrontendFrameCount, 2u);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartSample, 0u);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowEndSample, 320u);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartTimestampNs, 1000u);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowEndTimestampNs, 1000u + 320u * 62500);
    EXPECT_TRUE(ctx.inferenceInfo.audio.discontinuity);
    EXPECT_FALSE(ctx.inferenceInfo.audio.pcmRms);
    EXPECT_FLOAT_EQ(frontend.data[0], 0);
    EXPECT_FLOAT_EQ(frontend.data[256], 1);
    EXPECT_FLOAT_EQ(frontend.data[257], 1.0f - 0.97f);
    EXPECT_FLOAT_EQ(frontend.data.back(), 1.0f - 0.97f);
    op.finishAudioStream();
    ASSERT_TRUE(op.hasReadyAudioWindow());
    deliver(ctx, *source.window(640, 0), 320);
    const auto final = op.process(ctx);
    ASSERT_TRUE(final);
    EXPECT_EQ(*final, OpSignal::Continue);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartSample, 320u);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowEndSample, 640u);
    EXPECT_FALSE(ctx.inferenceInfo.audio.discontinuity);
    EXPECT_FLOAT_EQ(frontend.data[0], 1.0f - 0.97f);
    EXPECT_FLOAT_EQ(frontend.data.back(), 0);
    EXPECT_FALSE(op.hasReadyAudioWindow());
    EXPECT_EQ(frontend.ownedCalls, 3u);
    const auto drained = op.process(ctx);
    ASSERT_TRUE(drained);
    EXPECT_EQ(*drained, OpSignal::AbortChain);
    EXPECT_FALSE(ctx.audioFrontendFrameCount);
}

TEST(NemotronAudioPreprocess, DrainsBurstWithoutReappendingAndDiscardsIncompleteFrame) {
    Frontend frontend(672);
    NemotronAudioPreprocessOp op;
    ASSERT_TRUE(op.bind(0, {&op, &frontend}));
    opk::PcmRingBuffer source(673);
    ASSERT_TRUE(source.append(std::vector<float>(673, 0.5f)));
    opk::op::OpChainContext ctx;
    deliver(ctx, source.view(), 160, true);
    ASSERT_TRUE(op.process(ctx));
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartSample, 0u);
    ASSERT_TRUE(op.hasReadyAudioWindow());
    deliver(ctx, *source.window(673, 0), 160);
    ASSERT_TRUE(op.process(ctx));
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartSample, 160u);
    EXPECT_FALSE(op.hasReadyAudioWindow());
    op.finishAudioStream();
    for (const uint64_t start : {320u, 480u}) {
        ASSERT_TRUE(op.hasReadyAudioWindow());
        deliver(ctx, *source.window(673, 0), 160);
        ASSERT_TRUE(op.process(ctx));
        EXPECT_EQ(ctx.inferenceInfo.audio.windowStartSample, start);
        EXPECT_EQ(ctx.audioFrontendFrameCount, 1u);
    }
    EXPECT_FALSE(op.hasReadyAudioWindow());
}

TEST(NemotronAudioPreprocess, ResetDiscardsPendingAudioAndRestartsPreEmphasis) {
    Frontend frontend;
    NemotronAudioPreprocessOp op;
    ASSERT_TRUE(op.bind(0, {&op, &frontend}));
    opk::PcmRingBuffer source(1000);
    ASSERT_TRUE(source.append(std::vector<float>(1000, 1.0f)));
    opk::op::OpChainContext ctx;
    deliver(ctx, *source.window(0, 320), 320, true);
    ASSERT_TRUE(op.process(ctx));
    op.resetAudioStream();
    deliver(ctx, *source.window(500, 160), 320, true);
    ASSERT_TRUE(op.process(ctx));
    op.finishAudioStream();
    deliver(ctx, *source.window(660, 0), 320);
    ASSERT_TRUE(op.process(ctx));
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartSample, 500u);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowEndSample, 660u);
    EXPECT_EQ(ctx.audioFrontendFrameCount, 1u);
    EXPECT_TRUE(ctx.inferenceInfo.audio.discontinuity);
    EXPECT_FLOAT_EQ(frontend.data[256], 1.0f);
    EXPECT_FLOAT_EQ(frontend.data[416], 0.0f);
}

TEST(NemotronAudioPreprocess, DestinationFailuresDoNotConsumeInput) {
    Frontend frontend;
    NemotronAudioPreprocessOp op;
    ASSERT_TRUE(op.bind(0, {&op, &frontend}));
    opk::PcmRingBuffer source(640);
    ASSERT_TRUE(source.append(std::vector<float>(640, 1.0f)));
    opk::op::OpChainContext ctx;
    deliver(ctx, *source.window(0, 320), 320, true);
    ASSERT_TRUE(op.process(ctx));
    deliver(ctx, *source.window(320, 320), 320);
    frontend.failOwned = true;
    EXPECT_FALSE(op.process(ctx));
    frontend.failOwned = false;
    alignas(float) std::array<uint8_t, 832 * sizeof(float) + 1> bytes;
    bytes.fill(0xAB);
    const auto unchanged = bytes;
    frontend.overrideData = bytes.data() + 1;
    EXPECT_FALSE(op.process(ctx));
    EXPECT_EQ(bytes, unchanged);
    frontend.overrideData = nullptr;
    ASSERT_TRUE(op.process(ctx));
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartSample, 0u);
}

TEST(NemotronAudioPreprocess, RecoversTimingFromLaterChunkWithoutNegativeTimestamps) {
    Frontend frontend;
    NemotronAudioPreprocessOp op;
    ASSERT_TRUE(op.bind(0, {&op, &frontend}));
    opk::PcmRingBuffer source(640);
    ASSERT_TRUE(source.append(std::vector<float>(640, 1.0f)));
    opk::op::OpChainContext ctx;
    deliver(ctx, *source.window(0, 320), 320, true);
    ctx.inferenceInfo.audio.windowStartTimestampNs.reset();
    ASSERT_TRUE(op.process(ctx));
    deliver(ctx, *source.window(320, 320), 320);
    // Resampling delay can put sample zero before representable timestamp zero.
    ctx.inferenceInfo.audio.windowStartTimestampNs = 320u * 62500 - 1000000;
    ASSERT_TRUE(op.process(ctx));
    EXPECT_FALSE(ctx.inferenceInfo.audio.windowStartTimestampNs);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowEndTimestampNs, 19000000u);
    EXPECT_EQ(ctx.inferenceInfo.audio.sampleRateHz, 16000u);
    op.finishAudioStream();
    deliver(ctx, *source.window(640, 0), 320);
    ASSERT_TRUE(op.process(ctx));
    EXPECT_EQ(ctx.inferenceInfo.audio.windowStartTimestampNs, 19000000u);
    EXPECT_EQ(ctx.inferenceInfo.audio.windowEndTimestampNs, 39000000u);
}

TEST(NemotronAudioPreprocess, ValidatesBindingSelectionAndConfiguration) {
    Frontend frontend;
    NemotronAudioPreprocessOp op;
    EXPECT_FALSE(op.bind(1, {&frontend, &op}));
    EXPECT_FALSE(op.bind(0, {&op}));
    EXPECT_FALSE(op.bind(0, {&op, &op}));
    for (const auto shape : {opk::Shape(1, 512), opk::Shape(2, 832), opk::Shape(1, 833), opk::Shape(1, -1)}) {
        frontend.model.inputs[0].shape = shape;
        EXPECT_FALSE(op.bind(0, {&op, &frontend}));
        EXPECT_EQ(op.getRequiredAudioSamples(), 0u);
    }
    frontend.model.inputs[0].shape = opk::Shape(1, 832);
    frontend.model.inputs.push_back(frontend.model.inputs[0]);
    EXPECT_FALSE(op.bind(0, {&op, &frontend}));
    opk::AttributeMap attrs;
    attrs.set("inputAudioTensorIndex", int64_t{1});
    ASSERT_TRUE(op.configure(attrs));
    ASSERT_TRUE(op.bind(0, {&op, &frontend}));
    attrs.set("inputAudioTensorIndex", int64_t{16});
    EXPECT_FALSE(op.configure(attrs));
    EXPECT_FALSE(op.bind(0, {&op, &frontend}));
}

} // namespace
