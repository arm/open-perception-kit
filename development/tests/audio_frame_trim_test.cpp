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

#include "AudioFrameTrimOp.h"
#include "op/OpChainContext.h"

#include <gtest/gtest.h>
#include <numeric>
#include <vector>

namespace {
using opk::stdop::AudioFrameTrimOp;

TEST(AudioFrameTrim, FullAndPartialWindowsKeepThePrefixWithoutCopying) {
    AudioFrameTrimOp op;
    ASSERT_TRUE(op.configure({}));
    std::vector<float> data(101 * 128);
    std::iota(data.begin(), data.end(), 0.0f);
    const auto original = data;
    opk::op::OpChainContext context;
    context.inferenceOutputTensorCount = 1;
    for (const size_t frames : {100, 17, 1, 101}) {
        context.inferenceOutputTensors[0] = opk::TensorView(
            data.data(), data.size() * sizeof(float), opk::Shape(1, 101, 128),
            opk::Dtype::Float32, 1.0f, 0.0f);
        context.audioFrontendFrameCount = frames;
        const auto result = op.process(context);
        ASSERT_TRUE(result);
        EXPECT_EQ(*result, opk::op::OpSignal::Continue);
        const auto &view = context.inferenceOutputTensors[0];
        EXPECT_EQ(view.getData(), reinterpret_cast<const uint8_t *>(data.data()));
        EXPECT_EQ(view.getShape(), opk::Shape(1, static_cast<int>(frames), 128));
        EXPECT_EQ(view.getByteCount(), frames * 128 * sizeof(float));
        EXPECT_EQ(view.getCount(), frames * 128);
        EXPECT_FLOAT_EQ(view.get(view.getCount() - 1), original[frames * 128 - 1]);
        EXPECT_EQ(context.audioFrontendFrameCount, frames);
        EXPECT_EQ(data, original);
    }
}

TEST(AudioFrameTrim, SelectsOneOutputAndRejectsInvalidCountsWithoutChangingIt) {
    AudioFrameTrimOp op;
    ASSERT_TRUE(op.configure(opk::AttributeMap(nlohmann::json{{"outputTensorIndex", 1}})));
    std::vector<float> data(3 * 128, 2.0f);
    const opk::TensorView view(data.data(), data.size() * sizeof(float), opk::Shape(1, 3, 128),
                               opk::Dtype::Float32, 1.0f, 0.0f);
    opk::op::OpChainContext context;
    context.inferenceOutputTensorCount = 2;
    context.inferenceOutputTensors[0] = view;
    context.inferenceOutputTensors[1] = view;
    for (const auto frames : {std::optional<size_t>{}, std::optional<size_t>{0}, std::optional<size_t>{4}}) {
        context.audioFrontendFrameCount = frames;
        EXPECT_FALSE(op.process(context));
        EXPECT_EQ(context.inferenceOutputTensors[1].getShape(), view.getShape());
        EXPECT_EQ(context.inferenceOutputTensors[1].getByteCount(), view.getByteCount());
    }
    context.audioFrontendFrameCount = 2;
    ASSERT_TRUE(op.process(context));
    EXPECT_EQ(context.inferenceOutputTensors[0].getShape(), opk::Shape(1, 3, 128));
    EXPECT_EQ(context.inferenceOutputTensors[1].getShape(), opk::Shape(1, 2, 128));
    context.inferenceOutputTensorCount = 1;
    EXPECT_FALSE(op.process(context));
}

TEST(AudioFrameTrim, RejectsIncompatibleTensorViews) {
    AudioFrameTrimOp op;
    ASSERT_TRUE(op.configure({}));
    std::vector<float> data(3 * 128);
    opk::op::OpChainContext context;
    context.inferenceOutputTensorCount = 1;
    context.audioFrontendFrameCount = 2;
    const auto check = [&](const opk::TensorView &view) {
        context.inferenceOutputTensors[0] = view;
        EXPECT_FALSE(op.process(context));
    };
    check({data.data(), data.size() * sizeof(float), opk::Shape(3, 128), opk::Dtype::Float32, 1, 0});
    check({data.data(), data.size() * sizeof(float), opk::Shape(2, 3, 64), opk::Dtype::Float32, 1, 0});
    check({data.data(), data.size() * sizeof(float), opk::Shape(1, 3, 128), opk::Dtype::Int8, 1, 0});
    check({data.data(), sizeof(float), opk::Shape(1, 3, 128), opk::Dtype::Float32, 1, 0});
    check({nullptr, data.size() * sizeof(float), opk::Shape(1, 3, 128), opk::Dtype::Float32, 1, 0});
}

TEST(AudioFrameTrim, ValidatesAttributes) {
    AudioFrameTrimOp op;
    for (const auto &value : {nlohmann::json(-1), nlohmann::json(16), nlohmann::json("0"),
                              nlohmann::json(true), nlohmann::json(0.5)}) {
        EXPECT_FALSE(op.configure(opk::AttributeMap(nlohmann::json{{"outputTensorIndex", value}})));
    }
    EXPECT_FALSE(op.configure(opk::AttributeMap(nlohmann::json{{"frameCount", 100}})));
}
} // namespace
