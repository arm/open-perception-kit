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

#include "prompt_stage_test_state.h"

#include "mediaio/PixelBufferVideoFrame.h"
#include "op/OpChain.h"
#include "op/OpRef.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

class StagePayload final : public opk::PromptPayload {
  public:
    size_t ownedBytes() const override {
        return sizeof(*this);
    }
    opk::PromptFormat format() const override {
        return {"TEST", 1, 0};
    }
};

std::shared_ptr<const opk::PromptSnapshot> snapshot(const std::string &target = "prompted") {
    open_perception_kit::metadata::RequestEnvelopeT request;
    request.request_id = 17;
    request.revision = 1;
    request.destination = std::make_unique<open_perception_kit::metadata::RequestDestinationT>();
    request.destination->inference_instance = target;
    request.destination->source_name = "pipelineVideoFrame";
    const auto payload = std::make_shared<const StagePayload>();
    return std::make_shared<const opk::PromptSnapshot>("session", std::move(request), payload);
}

class PromptStageLifecycle : public ::testing::Test {
  protected:
    opk::op::OpChain chain;
    opk::op::OpChainContext context;
    PromptStageTestState prepare;
    PromptStageTestState inference;
    PromptStageTestState observer;

    void add(const std::string &name,
             const std::string &instanceId,
             PromptStageTestState &state,
             const size_t loopId = 0,
             const std::optional<opk::op::StageRole> role = std::nullopt) {
        opk::op::OpRef reference;
        const auto loaded = reference.bind(OPK_STAGE_TEST_OPS_PATH, name);
        ASSERT_TRUE(loaded) << loaded.error().info;
        reference->instanceId = instanceId;
        reference->loopId = loopId;
        opk::AttributeMap attributes;
        attributes.set("stateAddress",
                       static_cast<int64_t>(reinterpret_cast<std::uintptr_t>(&state)));
        const auto configured = reference->configure(attributes);
        ASSERT_TRUE(configured) << configured.error().info;
        chain.add(reference, role);
    }

    void standardStage() {
        add("Prepare", "prepare", prepare);
        add("Inference", "prompted", inference);
        add("Observe", "observe", observer);
    }

    void expectNoOutputAssociation() const {
        EXPECT_FALSE(context.inputsReadyForPrompt);
        EXPECT_FALSE(context.inferencePrompt);
    }
};

TEST_F(PromptStageLifecycle, IdlePromptStageDropsItsCacheAndContinuesAtTheNextController) {
    opk::op::OpRef first;
    ASSERT_TRUE(first.bind(OPK_STDOPS_PATH, "InferenceController"));
    opk::AttributeMap attributes;
    attributes.set("requirePrompt", true);
    ASSERT_TRUE(first->configure(attributes));
    chain.add(first, opk::op::StageRole::Controller);
    add("VendorCache", "holder", prepare);
    add("Inference", "idle", inference);

    opk::op::OpRef second;
    ASSERT_TRUE(second.bind(OPK_STDOPS_PATH, "InferenceController"));
    ASSERT_TRUE(second->configure({}));
    chain.add(second, opk::op::StageRole::Controller);
    PromptStageTestState independent;
    add("Inference", "independent", independent);
    ASSERT_TRUE(chain.bind());

    prepare.observed.push_back(snapshot());
    const std::weak_ptr<const opk::PromptSnapshot> previous = prepare.observed.front();
    context.videoFrames["pipelineVideoFrame"] =
        opk::mediaio::PixelBufferVideoFrame::take(std::vector<uint8_t>(12), 2, 2);
    ASSERT_TRUE(chain.execute(context));
    EXPECT_TRUE(previous.expired());
    EXPECT_EQ(prepare.calls, 0U);
    EXPECT_EQ(inference.calls, 0U);
    EXPECT_EQ(independent.calls, 1U);
}

TEST_F(PromptStageLifecycle, RejectsVendorImageAndPromptWriterClaimingTheSameInput) {
    add("VendorImage", "image", prepare);
    add("VendorInput", "writer", prepare);
    add("Inference", "prompted", inference);
    const auto result = chain.bind();
    ASSERT_FALSE(result);
    EXPECT_NE(result.error().info.find("nonoverlapping"), std::string::npos);
    prepare.imageIndex = 1;
    EXPECT_TRUE(chain.bind());
}

TEST_F(PromptStageLifecycle, IntermediateVendorCapabilityDoesNotClaimAnImageInput) {
    add("VendorImage", "filter", prepare, 0, opk::op::StageRole::IntermediateProcess);
    add("VendorInput", "writer", prepare, 0, opk::op::StageRole::InputPreprocess);
    add("Inference", "prompted", inference, 0, opk::op::StageRole::Inference);
    EXPECT_TRUE(chain.bind());
}

TEST_F(PromptStageLifecycle, RealParserAssociatesOnlyTheRevisionConsumedByInference) {
    // Exercise the writer and GenericPostprocess handoff with deterministic tensors.
    using namespace open_perception_kit::metadata;
    add("VendorInput", "writer", prepare);
    add("Inference", "prompted", inference);
    opk::op::OpRef parser;
    ASSERT_TRUE(parser.bind(OPK_STDOPS_PATH, "GenericPostprocess"));
    opk::AttributeMap attributes;
    attributes.set("parser", "MobileSamMaskParser");
    ASSERT_TRUE(parser->configure(attributes));
    chain.add(parser);
    ASSERT_TRUE(chain.bind());
    std::vector<float> logits(size_t{3} * 256 * 256, 1.0F);
    std::array<float, 3> scores{0.2F, 0.8F, 0.5F};
    inference.outputs.emplace_back(logits.data(),
                                   logits.size() * sizeof(float),
                                   opk::Shape(1, 3, 256, 256),
                                   opk::Dtype::Float32,
                                   1,
                                   0);
    inference.outputs.emplace_back(
        scores.data(), sizeof(scores), opk::Shape(1, 3), opk::Dtype::Float32, 1, 0);
    constexpr uint64_t parent = 42;
    open_perception_kit::FrameResults results;
    FrameContextT frame;
    frame.video = std::make_unique<VideoFrameContextT>();
    frame.video->object = open_perception_kit::makeObjectMeta(parent);
    frame.video->original_width = 2;
    frame.video->original_height = 2;
    results.add(std::move(frame));
    context.frameResults = &results;
    context.inferenceInfo.parentId = parent;
    context.inferenceInfo.image = {.width = 2,
                                   .height = 2,
                                   .modelWidth = 1024,
                                   .modelHeight = 1024,
                                   .frameId = parent,
                                   .frameWidth = 2,
                                   .frameHeight = 2};
    context.prompt = snapshot();
    const auto execution = chain.execute(context);
    ASSERT_TRUE(execution) << execution.error().info;
    ASSERT_EQ(results.count<PromptAssociationT>(), 1U);
    results.for_each<PromptAssociationT>([](const auto &association) {
        EXPECT_EQ(association.session_id, "session");
        EXPECT_EQ(association.request->request_id, 17U);
        EXPECT_EQ(association.request->revision, 1U);
        EXPECT_EQ(association.parent_id, 42U);
    });
}

TEST_F(PromptStageLifecycle, PostprocessOnlyChainRetainsCallerProvidedTensorViews) {
    add("Observe", "observe", observer);
    ASSERT_TRUE(chain.bind());
    const float value = 0.5F;
    context.inferenceOutputTensorCount = 1;
    context.inferenceOutputTensors[0] =
        opk::TensorView(&value, sizeof(value), opk::Shape(1), opk::Dtype::Float32, 1, 0);
    context.inferencePrompt = snapshot();
    ASSERT_TRUE(chain.execute(context));
    expectNoOutputAssociation();
    EXPECT_EQ(context.inferenceOutputTensorCount, 1U);
    EXPECT_TRUE(context.inferenceOutputTensors[0].isValid());
    EXPECT_FLOAT_EQ(context.inferenceOutputTensors[0].get(0), value);
}

TEST_F(PromptStageLifecycle, RealOcrPreparationCannotInheritEarlierPromptAssociation) {
    standardStage();
    PromptStageTestState crop;
    PromptStageTestState ocrInference;
    PromptStageTestState ocrObserver;
    add("Crop", "crop", crop);
    opk::op::OpRef ocr;
    ASSERT_TRUE(ocr.bind(OPK_STDOPS_PATH, "PaddleOcrPreprocess"));
    opk::AttributeMap attributes;
    attributes.set("mode", "detection");
    attributes.set("paddingValue", 0.0);
    ASSERT_TRUE(ocr->configure(attributes));
    chain.add(ocr);
    add("Inference", "ocr", ocrInference);
    add("Observe", "ocr-observer", ocrObserver);
    ASSERT_TRUE(chain.bind());
    context.prompt = snapshot();
    context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
        std::vector<uint8_t>(size_t{2} * 2 * 4, 128), 2, 2, opk::RawImagePixelFormat::Bgra);
    ASSERT_TRUE(chain.execute(context));
    ASSERT_EQ(observer.observed.size(), 1U);
    EXPECT_EQ(observer.observed.front(), context.prompt);
    ASSERT_EQ(ocrObserver.observed.size(), 1U);
    EXPECT_FALSE(ocrObserver.observed.front());
    EXPECT_FALSE(inference.sawAssociationDuringInference);
    EXPECT_FALSE(ocrInference.sawAssociationDuringInference);
    EXPECT_FALSE(ocrObserver.sawPreparedAfterInference);
    expectNoOutputAssociation();
    EXPECT_EQ(context.inferenceOutputTensorCount, 1U);
    EXPECT_TRUE(context.inferenceOutputTensors[0].isValid());
}

TEST_F(PromptStageLifecycle, ReusedInvocationDoesNotReusePreparationOrOutputAssociation) {
    standardStage();
    ASSERT_TRUE(chain.bind());
    context.prompt = snapshot();
    ASSERT_TRUE(chain.execute(context));
    ASSERT_EQ(observer.observed.back(), context.prompt);
    prepare.preparePrompt = false;
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(observer.observed.back());
    expectNoOutputAssociation();
}

TEST_F(PromptStageLifecycle, RepeatedInferenceConsumesPreparationOnlyOnce) {
    observer.breakAfter = 2;
    add("Prepare", "prepare", prepare, 1);
    add("Inference", "prompted", inference, 1);
    add("Observe", "observe", observer, 1);
    ASSERT_TRUE(chain.bind());
    context.prompt = snapshot();
    ASSERT_TRUE(chain.execute(context));
    EXPECT_EQ(prepare.calls, 1U);
    EXPECT_EQ(inference.calls, 2U);
    ASSERT_EQ(observer.observed.size(), 2U);
    EXPECT_EQ(observer.observed[0], context.prompt);
    EXPECT_FALSE(observer.observed[1]);
    expectNoOutputAssociation();
}

TEST_F(PromptStageLifecycle, WrongInferenceTargetFailsBeforeBackendInvocation) {
    standardStage();
    ASSERT_TRUE(chain.bind());
    context.prompt = snapshot("other");
    EXPECT_FALSE(chain.execute(context));
    EXPECT_EQ(inference.calls, 0U);
    EXPECT_EQ(observer.calls, 0U);
    expectNoOutputAssociation();
    EXPECT_EQ(context.inferenceOutputTensorCount, 0U);
}

TEST_F(PromptStageLifecycle, FailedInferenceDiscardsPartialOutputAndPreparedPrompt) {
    standardStage();
    ASSERT_TRUE(chain.bind());
    context.prompt = snapshot();
    inference.error = true;
    EXPECT_FALSE(chain.execute(context));
    EXPECT_EQ(observer.calls, 0U);
    expectNoOutputAssociation();
    EXPECT_EQ(context.inferenceOutputTensorCount, 0U);
    EXPECT_FALSE(context.inferenceOutputTensors[0].isValid());
    inference.error = false;
    prepare.preparePrompt = false;
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(observer.observed.back());
}

TEST_F(PromptStageLifecycle, SkippedInferenceDiscardsPartialOutputAndPreparedPrompt) {
    standardStage();
    ASSERT_TRUE(chain.bind());
    context.prompt = snapshot();
    inference.signal = opk::op::OpSignal::BreakLoop;
    ASSERT_TRUE(chain.execute(context));
    ASSERT_EQ(observer.observed.size(), 1U);
    EXPECT_FALSE(observer.observed.back());
    expectNoOutputAssociation();
    EXPECT_EQ(context.inferenceOutputTensorCount, 0U);
    EXPECT_FALSE(context.inferenceOutputTensors[0].isValid());
}

TEST_F(PromptStageLifecycle, EmptyAndInvalidOutputCannotPublishPromptAssociation) {
    standardStage();
    ASSERT_TRUE(chain.bind());
    context.prompt = snapshot();
    inference.produceOutput = false;
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(observer.observed.back());
    expectNoOutputAssociation();
    inference.produceOutput = true;
    inference.validOutput = false;
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(observer.observed.back());
    expectNoOutputAssociation();
}

TEST_F(PromptStageLifecycle, AbortedPreparationClearsOldOutputsAndDoesNotRunInference) {
    standardStage();
    ASSERT_TRUE(chain.bind());
    context.prompt = snapshot();
    ASSERT_TRUE(chain.execute(context));
    ASSERT_TRUE(context.inferencePrompt);
    prepare.signal = opk::op::OpSignal::AbortChain;
    ASSERT_TRUE(chain.execute(context));
    EXPECT_EQ(inference.calls, 1U);
    expectNoOutputAssociation();
    EXPECT_EQ(context.inferenceOutputTensorCount, 0U);
    EXPECT_FALSE(context.inferenceOutputTensors[0].isValid());
}

} // namespace
