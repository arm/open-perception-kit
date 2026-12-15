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

#include "InferenceOp.h"
#include "onnx_resize_fixture.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace {
class OnnxInputResize : public testing::Test {
  protected:
    std::filesystem::path directory;
    opk::onnx::InferenceOp op;
    nlohmann::json descriptor;

    void SetUp() override {
        auto pattern = (std::filesystem::temp_directory_path() / "opk-resize-XXXXXX").string();
        const auto *const created = mkdtemp(pattern.data());
        ASSERT_NE(created, nullptr);
        directory = created;
        std::ofstream graph(directory / "model.onnx", std::ios::binary);
        graph.write(reinterpret_cast<const char *>(onnxResizeFixture), sizeof(onnxResizeFixture));
        graph.close();
        descriptor = {
            {"version", "2.1.0"}, {"name", "resize-test"}, {"modelFile", "model.onnx"},
            {"dynamicOutput", true},
            {"inputTensors", {{{"shape", {1, 2, 128}}, {"dataKind", "RawTensorData"}},
                               {{"shape", {1, 0, 512}}, {"dataKind", "RawTensorData"}}}}};
    }
    void TearDown() override { std::filesystem::remove_all(directory); }

    opk::Result<void> configure() {
        const auto path = directory / "model.json";
        std::ofstream(path) << descriptor.dump();
        opk::AttributeMap attributes;
        attributes.set("modelDescriptor", path.string());
        attributes.set("intraOpNumThreads", int64_t{1});
        auto result = op.configure(attributes);
        if (!result) ADD_FAILURE() << result.error().info;
        return result;
    }
};

TEST_F(OnnxInputResize, ExecutesAfterGrowingShrinkingAndClearingInputs) {
    ASSERT_TRUE(configure());
    auto *const resizable = op.as<opk::op::OpInterfaceResizableInput>();
    ASSERT_NE(resizable, nullptr);
    for (const auto &[frames, cached] : {std::pair{104, 0}, std::pair{40, 13}, std::pair{8, 2}, std::pair{16, 0}}) {
        ASSERT_TRUE(resizable->resizeInputTensor(0, opk::Shape(1, frames, 128)));
        ASSERT_TRUE(resizable->resizeInputTensor(1, opk::Shape(1, cached, 512)));
        EXPECT_EQ(op.getModel().inputs[0].shape, opk::Shape(1, frames, 128));
        EXPECT_EQ(op.getModel().inputs[1].shape, opk::Shape(1, cached, 512));
        auto *const features = reinterpret_cast<float *>(op.getTensorDataAddress(0));
        EXPECT_TRUE(std::all_of(features, features + frames * 128, [](const float v) { return v == 0; }));
        std::fill_n(features, frames * 128, 0.25f);
        if (cached != 0)
            std::fill_n(reinterpret_cast<float *>(op.getTensorDataAddress(1)), cached * 512, 0.5f);
        opk::op::OpChainContext context;
        ASSERT_TRUE(op.process(context));
        ASSERT_EQ(context.inferenceOutputTensorCount, 2);
        EXPECT_EQ(context.inferenceOutputTensors[0].getShape(), opk::Shape(1, frames, 128));
        EXPECT_FLOAT_EQ(context.inferenceOutputTensors[0].get(frames * 128 - 1), 0.25f);
        EXPECT_FLOAT_EQ(context.inferenceOutputTensors[1].get(0), cached * 256.0f);
    }
}

TEST_F(OnnxInputResize, PreservesStorageOnNoOpAndFailure) {
    EXPECT_FALSE(op.resizeInputTensor(0, opk::Shape(1, 2, 128)));
    ASSERT_TRUE(configure());
    auto *const before = op.getTensorDataAddress(0);
    reinterpret_cast<float *>(before)[0] = 7.0f;
    ASSERT_TRUE(op.resizeInputTensor(0, opk::Shape(1, 2, 128)));
    EXPECT_EQ(op.getTensorDataAddress(0), before);
    for (const auto &shape : {opk::Shape(), opk::Shape(2, 128), opk::Shape(2, 2, 128),
                              opk::Shape(1, 2, 64), opk::Shape(1, -1, 128)}) {
        EXPECT_FALSE(op.resizeInputTensor(0, shape));
        EXPECT_EQ(op.getTensorDataAddress(0), before);
        EXPECT_EQ(op.getModel().inputs[0].shape, opk::Shape(1, 2, 128));
        EXPECT_FLOAT_EQ(reinterpret_cast<float *>(before)[0], 7.0f);
    }
    EXPECT_FALSE(op.resizeInputTensor(2, opk::Shape(1, 2, 128)));
    EXPECT_FALSE(op.resizeInputTensor(opk::MaxTensorCount, opk::Shape(1, 2, 128)));
}

TEST_F(OnnxInputResize, SameShapeKeepsSharedStorageAndResizeReleasesIt) {
    ASSERT_TRUE(configure());
    auto storage = std::make_shared<std::vector<float>>(2 * 128, 3.0f);
    const std::weak_ptr<void> owner = storage;
    auto *const pointer = reinterpret_cast<uint8_t *>(storage->data());
    ASSERT_TRUE(op.setSharedInputStorage(0, {pointer, storage->size() * sizeof(float)}, storage));
    storage.reset();
    ASSERT_TRUE(op.resizeInputTensor(0, opk::Shape(1, 2, 128)));
    EXPECT_FALSE(owner.expired());
    EXPECT_EQ(op.getTensorDataAddress(0), pointer);
    EXPECT_FALSE(op.resizeInputTensor(0, opk::Shape(1, 3, 129)));
    EXPECT_FALSE(owner.expired());
    ASSERT_TRUE(op.resizeInputTensor(0, opk::Shape(1, 3, 128)));
    EXPECT_TRUE(owner.expired());
    EXPECT_FLOAT_EQ(reinterpret_cast<float *>(op.getTensorDataAddress(0))[0], 0.0f);
    ASSERT_TRUE(configure());
    EXPECT_EQ(op.getModel().inputs[0].shape, opk::Shape(1, 2, 128));
    ASSERT_TRUE(op.resizeInputTensor(0, opk::Shape(1, 5, 128)));
}

TEST_F(OnnxInputResize, RejectsNonRawStaticOutputsAndAutomaticFeedback) {
    descriptor["inputTensors"][0]["dataKind"] = "AudioLogMel";
    ASSERT_TRUE(configure());
    EXPECT_FALSE(op.resizeInputTensor(0, opk::Shape(1, 3, 128)));
    descriptor["inputTensors"][0]["dataKind"] = "RawTensorData";
    descriptor["dynamicOutput"] = false;
    descriptor["outputTensors"] = {{{"shape", {1, 2, 128}}, {"dataKind", "RawTensorData"}, {"valueType", "Float32"}},
                                     {{"shape", {1, 1, 1}}, {"dataKind", "RawTensorData"}, {"valueType", "Float32"}}};
    ASSERT_TRUE(configure());
    EXPECT_FALSE(op.resizeInputTensor(0, opk::Shape(1, 3, 128)));
    descriptor["dynamicOutput"] = true;
    descriptor.erase("outputTensors");
    descriptor["inputTensors"][0]["matchShapeOutputIndex"] = 0;
    ASSERT_TRUE(configure());
    EXPECT_FALSE(op.resizeInputTensor(0, opk::Shape(1, 3, 128)));
    descriptor["inputTensors"][0].erase("matchShapeOutputIndex");
    descriptor["tensorFeedbacks"] = {{{"fromOutputTensorIndex", 0}, {"toInputTensorIndex", 0}, {"mode", "Copy"}}};
    ASSERT_TRUE(configure());
    EXPECT_FALSE(op.resizeInputTensor(0, opk::Shape(1, 3, 128)));
}
} // namespace
