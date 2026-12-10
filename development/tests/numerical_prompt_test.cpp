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

#include "GenericImagePreprocessOp.h"
#include "preproc/GenericImageTensorBuilder.h"

#include <gtest/gtest.h>

#include <array>
#include <vector>

namespace {

class FakeInference final : public opk::op::Op, public opk::op::OpInterfaceInference {
  public:
    FakeInference() {
        instanceId = "query";
        opk::ModelInput image;
        image.dataKind = opk::DataKind::ImageRgbChw;
        image.valueType = opk::Dtype::Float32;
        image.shape = opk::Shape(1, 3, 4, 4);
        opk::ModelInput auxiliary;
        auxiliary.valueType = opk::Dtype::Float32;
        auxiliary.shape = opk::Shape(1, 4);
        model.inputs = {image, auxiliary};
    }

    opk::Result<void> configure(const opk::AttributeMap &) override {
        return {};
    }
    opk::Result<void> bind(const size_t, const std::vector<opk::op::Op *> &) override {
        return {};
    }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &) override {
        return opk::op::OpSignal::Continue;
    }
    const opk::Model &getModel() const override {
        return model;
    }
    uint8_t *getTensorDataAddress(const size_t) const override {
        return nullptr;
    }

    opk::Model model;
};

// Binding-only stand-in; no synthetic input writer is used for model execution.
class AuxiliaryInputPreprocessor final : public opk::op::Op,
                                         public opk::op::OpInterfaceInferenceInputPreprocessor {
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
    opk::op::InferenceInputBinding getInputBinding() const override {
        return {target, source, inputs};
    }

    std::string target = "query";
    std::string source = "pipelineVideoFrame";
    std::vector<size_t> inputs{1};
};

TEST(GenericImageBinding, ExistingAdjacencyStillWorksAndInputRangeIsChecked) {
    FakeInference inference;
    opk::stdop::GenericImagePreprocessOp image;
    opk::AttributeMap attributes;
    attributes.set("inputImageTensorIndex", std::int64_t{0});
    ASSERT_TRUE(image.configure(attributes));
    EXPECT_TRUE(image.bind(0, {&image, &inference}));
    attributes.set("inferenceInstance", "query");
    ASSERT_TRUE(image.configure(attributes));
    EXPECT_TRUE(image.bind(0, {&image, &inference}));
    image.loopId = 1;
    EXPECT_FALSE(image.bind(0, {&image, &inference}));
    image.loopId = 0;
    attributes.set("inputImageTensorIndex", std::int64_t{15});
    ASSERT_TRUE(image.configure(attributes));
    EXPECT_FALSE(image.bind(0, {&image, &inference}));
    attributes.set("inputImageTensorIndex", std::int64_t{-1});
    EXPECT_FALSE(image.configure(attributes));
    attributes.set("inputImageTensorIndex", "0");
    EXPECT_FALSE(image.configure(attributes));
}

TEST(GenericImageBinding, AcceptsNonBoxInputPreprocessorsAndMultipleDisjointWriters) {
    FakeInference inference;
    const auto auxiliaryInput = inference.model.inputs[1];
    inference.model.inputs.push_back(auxiliaryInput);
    opk::stdop::GenericImagePreprocessOp image;
    opk::AttributeMap attributes;
    attributes.set("inferenceInstance", "query");
    ASSERT_TRUE(image.configure(attributes));
    AuxiliaryInputPreprocessor first;
    AuxiliaryInputPreprocessor second;
    second.inputs = {2};
    EXPECT_TRUE(image.bind(0, {&image, &first, &inference}));
    EXPECT_TRUE(image.bind(0, {&image, &first, &second, &inference}));
    EXPECT_EQ(image.imageTensorIndex(), 0U);

    second.inputs = {1};
    EXPECT_FALSE(image.bind(0, {&image, &first, &second, &inference}));
}

TEST(GenericImageBinding, RejectsMisroutedUndeclaredOutOfRangeAndDuplicateInputWriters) {
    FakeInference inference;
    opk::stdop::GenericImagePreprocessOp image;
    opk::AttributeMap attributes;
    attributes.set("inferenceInstance", "query");
    ASSERT_TRUE(image.configure(attributes));
    AuxiliaryInputPreprocessor auxiliary;
    const std::vector<opk::op::Op *> ops{&image, &auxiliary, &inference};
    auxiliary.target = "other";
    EXPECT_FALSE(image.bind(0, ops));
    auxiliary.target = "query";
    auxiliary.source = "other";
    EXPECT_FALSE(image.bind(0, ops));
    auxiliary.source = "pipelineVideoFrame";
    const std::array<std::vector<size_t>, 5> invalidInputs{
        {{}, {0}, {2}, {1, 1}, {opk::InvalidTensorIndex}}};
    for (const auto &inputs : invalidInputs) {
        auxiliary.inputs = inputs;
        EXPECT_FALSE(image.bind(0, ops));
    }
    auxiliary.inputs = {1};
    EXPECT_TRUE(image.bind(0, ops));
}

TEST(GenericImageBinding, RejectsInterveningLoopsInferenceAndMissingDownstreamTargets) {
    FakeInference inference;
    opk::stdop::GenericImagePreprocessOp image;
    opk::AttributeMap attributes;
    attributes.set("inferenceInstance", "query");
    ASSERT_TRUE(image.configure(attributes));
    AuxiliaryInputPreprocessor auxiliary;
    auxiliary.loopId = 1;
    EXPECT_FALSE(image.bind(0, {&image, &auxiliary, &inference}));
    auxiliary.loopId = 0;
    inference.loopId = 1;
    EXPECT_FALSE(image.bind(0, {&image, &auxiliary, &inference}));
    inference.loopId = 0;
    FakeInference intervening;
    intervening.instanceId = "other";
    EXPECT_FALSE(image.bind(0, {&image, &intervening, &auxiliary, &inference}));
    EXPECT_FALSE(image.bind(0, {&image, &auxiliary}));
    EXPECT_FALSE(image.bind(1, {&inference, &image, &auxiliary}));
    auxiliary.instanceId = "query";
    EXPECT_FALSE(image.bind(0, {&image, &auxiliary, &inference}));
}

TEST(PromptImageSampling, UsesExistingNearestNeighbourImageBuilder) {
    const std::array<uint8_t, 8> pixels{0, 0, 0, 255, 255, 255, 255, 255};
    std::array<float, 12> output{};
    opk::ImageOpDesc source{};
    source.surfaceWidth = 2;
    source.surfaceHeight = 1;
    source.rect = {0, 0, 2, 1};
    source.format = opk::RawImagePixelFormat::Bgra;
    source.type = opk::Dtype::Uint8;
    source.planeCount = 1;
    source.planes[0] = {pixels.data(), nullptr, pixels.size(), 8};
    opk::ImageOpDesc destination{};
    destination.surfaceWidth = 4;
    destination.surfaceHeight = 1;
    destination.rect = {0, 0, 4, 1};
    destination.type = opk::Dtype::Float32;
    destination.kind = opk::DataKind::ImageRgbChw;
    destination.planeCount = 1;
    destination.planes[0] = {
        nullptr, reinterpret_cast<uint8_t *>(output.data()), sizeof(output), 0};
    opk::stdop::preproc::GenericImageTensorBuilder builder;
    ASSERT_TRUE(builder.build({source, destination}));
    const std::array<float, 4> expected{0, 0, 1, 1};
    for (size_t channel = 0; channel < 3; ++channel) {
        for (size_t x = 0; x < expected.size(); ++x) {
            EXPECT_FLOAT_EQ(output[channel * 4 + x], expected[x]);
        }
    }
}

} // namespace
