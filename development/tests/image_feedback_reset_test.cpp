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
#include "mediaio/PixelBufferVideoFrame.h"
#include "op/OpChain.h"
#include <filesystem>
#include <gtest/gtest.h>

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
            rebind ? chain.invalidateImageState({}, "infer", {}, false, {"result-only"})
                   : chain.invalidateImageState({{boxes, "upstream/boxes"}}, "infer", {});
        ASSERT_FALSE(affected.empty());
        EXPECT_EQ(affected.back(), (opk::OutputReference{boxes, "infer/result-only"}));
        std::fill_n(state, 256, 1.0f);
        ASSERT_TRUE(chain.execute(context));
        EXPECT_TRUE(std::equal(fromOnes.begin(), fromOnes.end(), state));
    }
    results = {};
    std::fill_n(state, 256, 1.0f);
    chain.invalidateImageState({}, "infer", {}, true);
    ASSERT_TRUE(chain.execute(context));
    ASSERT_TRUE(chain.execute(context));
    EXPECT_TRUE(std::all_of(state, state + 256, [](const float value) { return value == 1.0f; }));
    addBox();
    ASSERT_TRUE(chain.execute(context));
    EXPECT_TRUE(std::equal(cold.begin(), cold.end(), state));
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(std::equal(cold.begin(), cold.end(), state));
}
