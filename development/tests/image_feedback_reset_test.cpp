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
#include "GenericPostprocessOp.h"
#include "mediaio/PixelBufferVideoFrame.h"
#include "op/OpChain.h"
#include <algorithm>
#include <array>
#include <filesystem>
#include <gtest/gtest.h>
#include <utility>

namespace opk::stdop {
// Replace the parser in the real plugin instance; no runtime registration API is needed.
struct GenericPostprocessTestAccess {
    static void setParser(opk::op::Op &op, std::unique_ptr<opk::TensorParser> parser) {
        static_cast<GenericPostprocessOp &>(op).parser = std::move(parser);
    }
};
} // namespace opk::stdop

TEST(ImageStateInvalidation, NativeParserReceivesLatchedFlagUntilSuccessfulParse) {
    struct RecordingParser final : opk::TensorParser {
        std::vector<bool> seen;
        bool fail = true;
        std::vector<opk::OutputCapability> getProvidedOutputs() const override {
            return {};
        }
        opk::Result<void> parse(const Input &input, open_perception_kit::FrameResults &) override {
            seen.push_back(input.inputsInvalidated);
            if (std::exchange(fail, false))
                return tl::unexpected(
                    OPK_ERROR(opk::ErrorFlag::InvalidData, "native fixture failure"));
            return {};
        }
    };
    opk::op::OpRef post;
    ASSERT_TRUE(post.bind(OPK_STDOPS_PATH, "GenericPostprocess"));
    post->instanceId = "parser";
    opk::AttributeMap attributes;
    ASSERT_TRUE(post->configure(attributes.set("parser", "DummyParser")));
    auto parser = std::make_unique<RecordingParser>();
    const auto *const recording = parser.get();
    opk::stdop::GenericPostprocessTestAccess::setParser(*post.get(), std::move(parser));
    opk::op::OpChain chain;
    chain.add(post);
    ASSERT_TRUE(chain.bind());
    open_perception_kit::FrameResults results;
    opk::op::OpChainContext context;
    context.frameResults = &results;
    chain.invalidateImageState(
        {}, "infer", {}, opk::op::ImageInvalidationScope::DependenciesOnly, {"parser"});
    EXPECT_FALSE(chain.execute(context));
    ASSERT_TRUE(chain.execute(context));
    ASSERT_TRUE(chain.execute(context));
    EXPECT_EQ(recording->seen, (std::vector<bool>{true, true, false}));
}

TEST(ImageStateInvalidation, SuccessfulControlSignalsAcknowledgeOnlyTheInvokedOp) {
    for (const auto *const signal : {"break-loop", "abort-chain"}) {
        opk::op::OpRef first, skipped;
        ASSERT_TRUE(first.bind(OPK_DELAY_PATH, "Delay"));
        ASSERT_TRUE(skipped.bind(OPK_DELAY_PATH, "Delay"));
        auto *const firstOp = first.get();
        auto *const skippedOp = skipped.get();
        firstOp->loopId = skippedOp->loopId = 1;
        opk::AttributeMap stop, pending, acknowledged;
        ASSERT_TRUE(firstOp->configure(stop.set(signal, true).set("expect-invalidated", true)));
        ASSERT_TRUE(skippedOp->configure(pending.set("expect-invalidated", true)));
        opk::op::OpChain chain;
        chain.add(first);
        chain.add(skipped);
        ASSERT_TRUE(chain.bind());
        opk::op::OpChainContext context;
        chain.invalidateImageState({}, "infer", {}, opk::op::ImageInvalidationScope::SourceBasis);
        ASSERT_TRUE(chain.execute(context));
        // Resume as an unlooped chain: the skipped Op still has its notification.
        firstOp->loopId = skippedOp->loopId = 0;
        acknowledged.set("expect-invalidated", false);
        ASSERT_TRUE(firstOp->configure(acknowledged));
        ASSERT_TRUE(chain.execute(context));
        ASSERT_TRUE(skippedOp->configure(acknowledged));
        ASSERT_TRUE(chain.execute(context));
    }
}

#ifdef OPK_PYTHONOPS_PATH
TEST(ImageStateInvalidation, SkippedAndFailedCallbacksPreserveNotificationAndIndependentState) {
    using opk::op::ImageInvalidationScope;
    using namespace open_perception_kit::metadata;
    opk::op::OpChain chain;
    opk::op::OpRef before, controller, gate, affected, sibling;
    ASSERT_TRUE(before.bind(OPK_PYTHONOPS_PATH, "PythonScript"));
    ASSERT_TRUE(controller.bind(OPK_STDOPS_PATH, "InferenceController"));
    ASSERT_TRUE(gate.bind(OPK_DELAY_PATH, "Delay"));
    ASSERT_TRUE(affected.bind(OPK_PYTHONOPS_PATH, "PythonScript"));
    ASSERT_TRUE(sibling.bind(OPK_PYTHONOPS_PATH, "PythonScript"));
    controller->libName = "opk-std-ops";
    controller->opName = "InferenceController";
    before->instanceId = "before";
    controller->instanceId = "controller";
    gate->instanceId = "gate";
    affected->instanceId = "affected";
    sibling->instanceId = "sibling";
    controller->loopId = gate->loopId = affected->loopId = sibling->loopId = 1;
    const auto boxes = opk::outputCapability<BoxDetectionsT>().payloadType;
    opk::AttributeMap attrs;
    attrs.set("script",
              (std::filesystem::path(OPK_REPOSITORY_ROOT) /
               "development/tests/python_script_op/invalidated_state.py")
                  .string());
    ASSERT_TRUE(before->configure(attrs));
    ASSERT_TRUE(sibling->configure(attrs));
    auto input = std::make_shared<opk::AttributeMap>();
    input->set("inputId", "input").set("payloadType", boxes).set("producerId", "upstream/boxes");
    attrs.setArray("requiredInputs", opk::AttributeValue::Array{opk::AttributeValue(input)});
    ASSERT_TRUE(affected->configure(attrs));
    opk::AttributeMap source, consume;
    ASSERT_TRUE(controller->configure(source.set("sourceProducer", "detector")));
    ASSERT_TRUE(gate->configure(consume.set("consume-crop", true)));
    chain.add(before);
    chain.add(controller, opk::op::StageRole::Controller);
    chain.add(gate);
    chain.add(affected);
    chain.add(sibling);
    ASSERT_TRUE(chain.bind());
    // Rows are expected notification, callback failure mode, retained observation count.
    std::array<float, 30> beforeCalls{0, 0, 1, 0, 0, 2, 0, 0, 3, 0, 0, 4, 0, 0, 5,
                                      0, 0, 6, 0, 0, 7, 0, 0, 8, 1, 0, 1, 0, 0, 2};
    std::array<float, 30> affectedCalls{0, 0, 1, 0, 0, 2, 1, 1, 0, 1, 2, 0, 1, 0, 1,
                                        1, 0, 1, 0, 0, 2, 1, 0, 1, 1, 1, 0, 1, 0, 1};
    std::array<float, 21> siblingCalls{0, 0, 1, 0, 0, 2, 0, 0, 3, 0, 0,
                                       4, 0, 0, 5, 1, 0, 1, 1, 0, 1};
    opk::op::OpChainContext context;
    open_perception_kit::FrameResults results;
    context.frameResults = &results;
    context.inferenceInfo.inferElementId = "infer";
    context.inferenceInfo.image = {
        .width = 16, .height = 16, .frameId = 1, .frameWidth = 16, .frameHeight = 16};
    context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
        std::vector<uint8_t>(size_t{16} * 16 * 3), 16, 16);
    const auto invoke = [&] {
        // Each invocation supplies fresh synthetic outputs. OpChain deliberately
        // clears failed inference outputs and prompt associations between calls.
        context.inferenceOutputTensorCount = 3;
        context.inferenceOutputTensors[0] = opk::TensorView(
            beforeCalls.data(), sizeof(beforeCalls), opk::Shape(10, 3), opk::Dtype::Float32, 1, 0);
        context.inferenceOutputTensors[1] = opk::TensorView(affectedCalls.data(),
                                                            sizeof(affectedCalls),
                                                            opk::Shape(10, 3),
                                                            opk::Dtype::Float32,
                                                            1,
                                                            0);
        context.inferenceOutputTensors[2] = opk::TensorView(
            siblingCalls.data(), sizeof(siblingCalls), opk::Shape(7, 3), opk::Dtype::Float32, 1, 0);
        return chain.execute(context);
    };
    const auto addBox = [&] {
        BoxDetectionsT payload;
        const auto producer = open_perception_kit::makeProducerInfo("detector", "test", "");
        payload.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
        auto box = std::make_unique<BoxDetectionT>();
        box->object = open_perception_kit::makeObjectMeta();
        box->box =
            open_perception_kit::makeImageBoundingBox(context.inferenceInfo.image, 0, 0, 16, 16);
        payload.detections.push_back(std::move(box));
        results.add(std::move(payload));
    };
    const auto execute = [&] {
        const auto result = invoke();
        EXPECT_TRUE(result) << (result ? "" : result.error().info);
    };
    addBox();
    execute();
    execute();
    chain.invalidateImageState({{boxes, "upstream/boxes"}}, "infer", {});
    results = {};
    execute(); // Empty crop loop: affected and sibling are not invoked.
    chain.invalidateImageState({{boxes, "upstream/boxes"}}, "infer", {});
    addBox();
    EXPECT_FALSE(invoke()); // Exception must not acknowledge.
    EXPECT_FALSE(invoke()); // Nor a non-None return.
    execute();
    addBox();
    chain.invalidateImageState({{boxes, "upstream/boxes"}}, "infer", {});
    execute(); // Two crops: no repeated notification after the first success.
    results = {};
    addBox();
    chain.invalidateImageState({}, "infer", {}, ImageInvalidationScope::LocalRoi);
    execute(); // Pre-controller state survives; both image-stage callbacks reset.
    chain.invalidateImageState({}, "infer", {}, ImageInvalidationScope::SourceBasis);
    context.frameResults = nullptr;
    const auto wrapperFailure = invoke();
    ASSERT_FALSE(wrapperFailure);
    EXPECT_NE(wrapperFailure.error().info.find("requires FrameResults"), std::string::npos);
    context.frameResults = &results;
    EXPECT_FALSE(invoke()); // Earlier successful callback still acknowledges.
    execute();
}
#endif

TEST(ImageStateInvalidation, CustomTensorWriterInvalidatesFollowingParserUntilNextInference) {
    using namespace open_perception_kit::metadata;
    using opk::op::ImageInvalidationScope;
    const auto boxes = opk::outputCapability<BoxDetectionsT>().payloadType;
    const auto presences = opk::outputCapability<PersonPresencesT>().payloadType;
    opk::op::OpRef inference, writer, parser, sibling, nextInference, independent;
    ASSERT_TRUE(inference.bind(OPK_DELAY_PATH, "Inference"));
    ASSERT_TRUE(writer.bind(OPK_DELAY_PATH, "Delay"));
    ASSERT_TRUE(parser.bind(OPK_STDOPS_PATH, "GenericPostprocess"));
    ASSERT_TRUE(sibling.bind(OPK_DELAY_PATH, "Delay"));
    ASSERT_TRUE(nextInference.bind(OPK_DELAY_PATH, "Inference"));
    ASSERT_TRUE(independent.bind(OPK_DELAY_PATH, "Delay"));
    inference->instanceId = "before";
    writer->instanceId = "writer";
    parser->instanceId = "parser";
    sibling->instanceId = "sibling";
    nextInference->instanceId = "next";
    independent->instanceId = "independent";
    opk::AttributeMap empty, inputs, parse, noReset;
    ASSERT_TRUE(inference->configure(empty));
    ASSERT_TRUE(nextInference->configure(empty));
    ASSERT_TRUE(writer->configure(inputs.set("required-payload-type", boxes)
                                      .set("required-producer", "upstream/yes")
                                      .set("replace-tensors-from-input", true)));
    ASSERT_TRUE(parser->configure(parse.set("parser", "PersonClassificationParser")));
    ASSERT_TRUE(independent->configure(noReset.set("expect-invalidated", false)));
    ASSERT_TRUE(sibling->configure(noReset));
    auto *const siblingOp = sibling.get();
    opk::op::OpChain chain;
    chain.add(inference);
    chain.add(writer);
    chain.add(parser);
    chain.add(sibling);
    chain.add(nextInference);
    chain.add(independent);
    ASSERT_TRUE(chain.bind());
    open_perception_kit::FrameResults results;
    for (const auto &[id, confidence] : {std::pair{"upstream/yes", .9f}, {"upstream/no", .1f}}) {
        BoxDetectionsT payload;
        const auto producer = open_perception_kit::makeProducerInfo(id, "test", "");
        payload.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
        auto box = std::make_unique<BoxDetectionT>();
        box->object = open_perception_kit::makeObjectMeta();
        box->confidence = confidence;
        payload.detections.push_back(std::move(box));
        results.add(std::move(payload));
    }
    opk::op::OpChainContext context;
    context.frameResults = &results;
    context.inferenceInfo.inferElementId = "infer";
    context.inferenceInfo.image = {
        .width = 64, .height = 48, .frameId = 1, .frameWidth = 64, .frameHeight = 48};
    ASSERT_TRUE(chain.execute(context));
    for (const bool rebind : {false, true}) {
        opk::AttributeMap dirty;
        ASSERT_TRUE(siblingOp->configure(dirty.set("expect-invalidated", true)));
        const std::vector<opk::InputBinding> bindings{
            {"writer", "input", boxes, rebind ? "upstream/no" : "upstream/yes"}};
        context.inputBindings = std::make_shared<const std::vector<opk::InputBinding>>(bindings);
        const auto affected = chain.invalidateImageState(
            rebind ? std::vector<opk::OutputReference>{}
                   : std::vector<opk::OutputReference>{{boxes, "upstream/yes"}},
            "infer",
            bindings,
            ImageInvalidationScope::DependenciesOnly,
            rebind ? std::vector<std::string>{"writer"} : std::vector<std::string>{});
        EXPECT_NE(std::ranges::find(affected, opk::OutputReference{presences, "infer/parser"}),
                  affected.end());
        ASSERT_TRUE(chain.execute(context));
    }
    bool lastDecision = true;
    results.for_each<PersonPresencesT>(
        [&](const auto &p) { lastDecision = p.presences[0]->result->person_present; });
    EXPECT_FALSE(lastDecision);
    // Known read-only parser invalidation must not dirty the next custom Op.
    const auto affected = chain.invalidateImageState(
        {}, "infer", {}, ImageInvalidationScope::DependenciesOnly, {"parser"});
    EXPECT_EQ(affected,
              (std::vector<opk::OutputReference>{
                  {presences, "infer/parser"},
                  {opk::outputCapability<ScopedPersonPresencesT>().payloadType, "infer/parser"}}));
    ASSERT_TRUE(siblingOp->configure(noReset));
    ASSERT_TRUE(chain.execute(context));
}

TEST(ImageStateInvalidation, IndependentBoundImageWriterDoesNotInheritPreviousModelInvalidation) {
    using namespace opk::op;
    using namespace open_perception_kit::metadata;
    const auto boxes = opk::outputCapability<BoxDetectionsT>().payloadType;
    OpRef controllerA, imageA, modelA, outputA, controllerB, reader, imageB, modelB, outputB;
    for (auto *const controller : {&controllerA, &controllerB})
        ASSERT_TRUE(controller->bind(OPK_STDOPS_PATH, "InferenceController"));
    for (auto *const image : {&imageA, &imageB})
        ASSERT_TRUE(image->bind(OPK_STDOPS_PATH, "GenericImagePreprocess"));
    for (auto *const model : {&modelA, &modelB})
        ASSERT_TRUE(model->bind(OPK_DELAY_PATH, "Inference"));
    for (auto *const output : {&outputA, &outputB, &reader})
        ASSERT_TRUE(output->bind(OPK_DELAY_PATH, "Delay"));
    controllerA->instanceId = "a-controller";
    imageA->instanceId = "a-image";
    modelA->instanceId = "A";
    outputA->instanceId = "a-output";
    controllerB->instanceId = "b-controller";
    imageB->instanceId = "b-image";
    modelB->instanceId = "B";
    outputB->instanceId = "b-output";
    reader->instanceId = "custom-reader";
    opk::AttributeMap source, firstImage, secondImage, expected, output, empty;
    ASSERT_TRUE(controllerA->configure(source.set("sourceProducer", "upstream/A")));
    ASSERT_TRUE(controllerB->configure(empty));
    ASSERT_TRUE(imageA->configure(firstImage.set("inferenceInstance", "A")));
    ASSERT_TRUE(imageB->configure(
        secondImage.set("inferenceInstance", "B").set("inputImageSourceName", "b-video")));
    ASSERT_TRUE(modelA->configure(expected.set("expect-feedback-reset", false)));
    ASSERT_TRUE(modelB->configure(expected));
    ASSERT_TRUE(outputA->configure(output.set("provided-payload-type", boxes)));
    ASSERT_TRUE(outputB->configure(output.set("expect-invalidated", false)));
    ASSERT_TRUE(reader->configure(expected.set("expect-invalidated", false)));
    auto *const backendA = modelA.get();
    auto *const backendB = modelB.get();
    auto *const readerOp = reader.get();
    auto *const resultB = outputB.get();
    OpChain chain;
    for (auto *const operation : {&controllerA,
                                  &imageA,
                                  &modelA,
                                  &outputA,
                                  &controllerB,
                                  &reader,
                                  &imageB,
                                  &modelB,
                                  &outputB})
        chain.add(*operation);
    ASSERT_TRUE(chain.bind());
    open_perception_kit::FrameResults results;
    for (const auto *const id : {"upstream/A", "rebound/A"}) {
        BoxDetectionsT payload;
        const auto producer = open_perception_kit::makeProducerInfo(id, "fixture", "");
        payload.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
        auto box = std::make_unique<BoxDetectionT>();
        box->object = open_perception_kit::makeObjectMeta();
        box->box = open_perception_kit::makeImageBoundingBox(
            {.width = 16, .height = 16, .frameId = 1, .frameWidth = 16, .frameHeight = 16},
            2,
            2,
            8,
            8);
        payload.detections.push_back(std::move(box));
        results.add(std::move(payload));
    }
    OpChainContext context;
    context.frameResults = &results;
    context.inferenceInfo.inferElementId = "infer";
    context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
        std::vector<uint8_t>(size_t{16} * 16 * 3), 16, 16);
    context.videoFrames["b-video"] = context.videoFrames["pipelineVideoFrame"];
    ASSERT_TRUE(chain.execute(context));
    for (const bool rebind : {false, true}) {
        const std::vector<opk::InputBinding> bindings{
            {"a-controller", "input", boxes, rebind ? "rebound/A" : "upstream/A"}};
        context.inputBindings = std::make_shared<const std::vector<opk::InputBinding>>(bindings);
        const auto affected = chain.invalidateImageState(
            rebind ? std::vector<opk::OutputReference>{}
                   : std::vector<opk::OutputReference>{{boxes, "upstream/A"}},
            "infer",
            bindings,
            ImageInvalidationScope::DependenciesOnly,
            rebind ? std::vector<std::string>{"a-controller"} : std::vector<std::string>{});
        EXPECT_NE(std::ranges::find(affected, opk::OutputReference{boxes, "infer/a-output"}),
                  affected.end());
        EXPECT_EQ(std::ranges::find(affected, opk::OutputReference{boxes, "infer/b-output"}),
                  affected.end());
        ASSERT_TRUE(backendA->configure(expected.set("expect-feedback-reset", true)));
        ASSERT_TRUE(readerOp->configure(expected.set("expect-invalidated", true)));
        // Stop in the real B image writer to observe its per-invocation notification.
        context.videoFrames.erase("b-video");
        const auto missingImage = chain.execute(context);
        ASSERT_FALSE(missingImage);
        EXPECT_NE(missingImage.error().info.find("needs VideoFrame 'b-video'"), std::string::npos);
        EXPECT_FALSE(context.inputsInvalidated);
        context.videoFrames["b-video"] = context.videoFrames["pipelineVideoFrame"];
        ASSERT_TRUE(backendA->configure(expected.set("expect-feedback-reset", false)));
        ASSERT_TRUE(readerOp->configure(expected.set("expect-invalidated", false)));
        ASSERT_TRUE(chain.execute(
            context)); // B verifies no feedback reset; its output verifies no notification.
    }
    const auto affected = chain.invalidateImageState(
        {}, "infer", {}, ImageInvalidationScope::DependenciesOnly, {"b-image"});
    EXPECT_NE(std::ranges::find(affected, opk::OutputReference{boxes, "infer/b-output"}),
              affected.end());
    ASSERT_TRUE(backendB->configure(expected.set("expect-feedback-reset", true)));
    ASSERT_TRUE(resultB->configure(output.set("expect-invalidated", true)));
    ASSERT_TRUE(chain.execute(context)); // A genuinely invalidated bound writer must still reset B.
    OpRef paddle;
    ASSERT_TRUE(paddle.bind(OPK_STDOPS_PATH, "PaddleOcrPreprocess"));
    ASSERT_NE(paddle->as<OpInterfaceImageInputPreprocessor>(), nullptr);
    EXPECT_FALSE(paddle->as<OpInterfaceImageInputPreprocessor>()->usesInferenceOutputs());
}

TEST(ImageFeedbackReset, BoundInputWriterAndControllerFreeSourceResetReachModel) {
    opk::op::OpRef writer, model;
    ASSERT_TRUE(writer.bind(OPK_DELAY_PATH, "InputWriter"));
    ASSERT_TRUE(model.bind(OPK_DELAY_PATH, "Inference"));
    writer->instanceId = "writer";
    model->instanceId = "model";
    opk::AttributeMap input, expected;
    const auto boxes =
        opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType;
    ASSERT_TRUE(writer->configure(
        input.set("required-payload-type", boxes).set("required-producer", "detector")));
    ASSERT_TRUE(model->configure(expected.set("expect-feedback-reset", true)));
    auto *const backend = model.get();
    opk::op::OpChain chain;
    chain.add(writer);
    chain.add(model);
    ASSERT_TRUE(chain.bind());
    open_perception_kit::FrameResults results;
    opk::op::OpChainContext context;
    context.frameResults = &results;
    chain.invalidateImageState({{boxes, "detector"}}, "infer", {});
    ASSERT_TRUE(backend->configure(expected.set("expect-feedback-reset", false)));
    EXPECT_FALSE(chain.execute(context)); // Failed model invocation must not acknowledge the reset.
    ASSERT_TRUE(backend->configure(expected.set("expect-feedback-reset", true)));
    ASSERT_TRUE(chain.execute(context));
    ASSERT_TRUE(backend->configure(expected.set("expect-feedback-reset", false)));
    ASSERT_TRUE(chain.execute(context));
    chain.invalidateImageState({}, "infer", {}, opk::op::ImageInvalidationScope::SourceBasis);
    ASSERT_TRUE(backend->configure(expected.set("expect-feedback-reset", true)));
    ASSERT_TRUE(chain.execute(context));
}

TEST(ImageFeedbackReset, EmptyCropLoopsRetainPendingResetUntilActualOnnxExecution) {
    // Use the available recurrent ONNX fixture to exercise the real feedback
    // storage/reset path. This tests scheduling, not image-model accuracy.
    const auto model =
        std::filesystem::path(OPK_REPOSITORY_ROOT) / "config/models/silero-vad/model.json";
    if (!std::filesystem::exists(model.parent_path() / "silero_vad.onnx"))
        GTEST_SKIP() << "Silero recurrent fixture is unavailable";
    opk::op::OpRef controller, gate, inference, postprocessor;
    ASSERT_TRUE(controller.bind(OPK_STDOPS_PATH, "InferenceController"));
    ASSERT_TRUE(gate.bind(OPK_DELAY_PATH, "Delay"));
    ASSERT_TRUE(inference.bind(OPK_ONNXOPS_PATH, "Inference"));
    ASSERT_TRUE(postprocessor.bind(OPK_DELAY_PATH, "Delay"));
    controller->libName = "opk-std-ops";
    controller->opName = "InferenceController";
    controller->instanceId = "crop";
    gate->instanceId = "gate";
    inference->instanceId = "inference";
    postprocessor->instanceId = "result-only";
    controller->loopId = gate->loopId = inference->loopId = postprocessor->loopId = 1;
    opk::AttributeMap controllerAttributes, gateAttributes, inferenceAttributes, resultAttributes;
    ASSERT_TRUE(controller->configure(controllerAttributes.set("sourceProducer", "detector")));
    ASSERT_TRUE(gate->configure(gateAttributes.set("consume-crop", true)));
    ASSERT_TRUE(inference->configure(inferenceAttributes.set("modelDescriptor", model.string())));
    const auto boxes =
        opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType;
    ASSERT_TRUE(postprocessor->configure(resultAttributes.set("required-payload-type", boxes)
                                             .set("required-producer", "upstream/boxes")
                                             .set("provided-payload-type", boxes)));
    const auto *const backend = inference->as<opk::op::OpInterfaceInference>();
    ASSERT_NE(backend, nullptr);
    auto *const pcm = reinterpret_cast<float *>(backend->getTensorDataAddress(0));
    auto *const state = reinterpret_cast<float *>(backend->getTensorDataAddress(1));
    std::fill_n(pcm, 576, 0.0f);
    std::fill_n(state, 256, 0.0f);
    opk::op::OpChain chain;
    chain.add(controller, opk::op::StageRole::Controller);
    chain.add(gate);
    chain.add(inference);
    chain.add(postprocessor);
    ASSERT_TRUE(chain.bind());
    open_perception_kit::FrameResults results;
    opk::op::OpChainContext context;
    context.frameResults = &results;
    context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
        std::vector<uint8_t>(size_t{16} * 16 * 3), 16, 16);
    const auto addBox = [&] {
        open_perception_kit::metadata::BoxDetectionsT boxes;
        const auto producer = open_perception_kit::makeProducerInfo("detector", "test", "");
        boxes.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
        auto box = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
        box->object = open_perception_kit::makeObjectMeta();
        box->box = open_perception_kit::makeImageBoundingBox(
            {.width = 16, .height = 16, .frameId = 1, .frameWidth = 16, .frameHeight = 16},
            0,
            0,
            16,
            16);
        boxes.detections.push_back(std::move(box));
        results.add(std::move(boxes));
    };
    addBox();
    ASSERT_TRUE(chain.execute(context));
    const std::vector<float> cold(state, state + 256);
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(std::equal(cold.begin(), cold.end(), state));
    // A result-only dependency/rebinding must not clear the model's recurrent
    // inputs. Compare real ONNX execution against the same nonzero initial state.
    std::fill_n(state, 256, 1.0f);
    ASSERT_TRUE(chain.execute(context));
    const std::vector<float> fromOnes(state, state + 256);
    ASSERT_NE(cold, fromOnes);
    for (const bool rebind : {false, true}) {
        const auto affected =
            rebind ? chain.invalidateImageState({},
                                                "infer",
                                                {},
                                                opk::op::ImageInvalidationScope::DependenciesOnly,
                                                {"result-only"})
                   : chain.invalidateImageState({{boxes, "upstream/boxes"}}, "infer", {});
        ASSERT_FALSE(affected.empty());
        EXPECT_EQ(affected.back(), (opk::OutputReference{boxes, "infer/result-only"}));
        std::fill_n(state, 256, 1.0f);
        ASSERT_TRUE(chain.execute(context));
        EXPECT_TRUE(std::equal(fromOnes.begin(), fromOnes.end(), state));
    }
    results = {};
    std::fill_n(state, 256, 1.0f);
    chain.invalidateImageState({}, "infer", {}, opk::op::ImageInvalidationScope::LocalRoi);
    ASSERT_TRUE(chain.execute(context));
    ASSERT_TRUE(chain.execute(context));
    EXPECT_TRUE(std::all_of(state, state + 256, [](const float value) { return value == 1.0f; }));
    addBox();
    ASSERT_TRUE(chain.execute(context));
    EXPECT_TRUE(std::equal(cold.begin(), cold.end(), state));
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(std::equal(cold.begin(), cold.end(), state));
}
