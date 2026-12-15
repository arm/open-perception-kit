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

#include "buffered_stage_test_ops.h"
#include "op/OpChain.h"
#include <gtest/gtest.h>

namespace {
using namespace buffered_test;
class BufferedOpChain : public testing::Test {
  protected:
    opk::op::OpChain chain;
    opk::op::OpChainContext context;
    std::vector<float> input;
    template<class T> T *add(const char *name) {
        opk::op::OpRef ref;
        const auto loaded = ref.bind(BUFFERED_STAGE_PLUGIN, name);
        if (!loaded) throw std::runtime_error(loaded.error().info);
        auto *const result = dynamic_cast<T *>(ref.get());
        if (!result) throw std::runtime_error("Test operation type mismatch");
        chain.add(ref);
        return result;
    }
    opk::Result<void> push(std::initializer_list<float> values) {
        input = values;
        context.inferenceOutputTensorCount = 1;
        context.inferenceOutputTensors[0] = opk::TensorView(input.data(), input.size() * sizeof(float),
            opk::Shape(static_cast<int>(input.size())), opk::Dtype::Float32, 1, 0);
        return chain.execute(context);
    }
};

TEST_F(BufferedOpChain, IngestsOnceAndDrainsOnlyTheSuffix) {
    auto *const prefix = add<Pass>("Pass");
    auto *const buffer = add<Buffer>("Buffer");
    auto *const sink = add<Sink>("Sink");
    ASSERT_TRUE(chain.bind());
    ASSERT_TRUE(push({1}));
    EXPECT_TRUE(sink->seen.empty());
    EXPECT_EQ(context.inferenceOutputTensorCount, 0);
    ASSERT_TRUE(push({2, 3, 4, 5}));
    EXPECT_EQ(prefix->calls, 2);
    EXPECT_EQ(buffer->calls, 2);
    EXPECT_EQ(sink->seen, (std::vector<float>{3, 7}));
    EXPECT_EQ(sink->metadata, (std::vector<size_t>{1, 2}));
    const auto finished = chain.finishBufferedStages(context);
    ASSERT_TRUE(finished);
    EXPECT_TRUE(*finished);
    EXPECT_EQ(sink->seen, (std::vector<float>{3, 7, 5}));
    EXPECT_EQ(prefix->calls, 2);
    EXPECT_EQ(buffer->calls, 2);
    const auto repeated = chain.finishBufferedStages(context);
    ASSERT_TRUE(repeated);
    EXPECT_FALSE(*repeated);
    EXPECT_FALSE(push({6}));
}

TEST_F(BufferedOpChain, FinishesCascadedBuffersInUpstreamOrder) {
    auto *const first = add<Buffer>("Buffer");
    auto *const second = add<Buffer>("Buffer");
    auto *const sink = add<Sink>("Sink");
    ASSERT_TRUE(chain.bind());
    ASSERT_TRUE(push({1, 2, 3, 4, 5}));
    EXPECT_EQ(sink->seen, (std::vector<float>{10}));
    ASSERT_TRUE(chain.finishBufferedStages(context));
    EXPECT_EQ(sink->seen, (std::vector<float>{10, 5}));
    EXPECT_TRUE(first->finished);
    EXPECT_TRUE(second->finished);
    EXPECT_EQ(first->calls, 1);
    EXPECT_EQ(second->calls, 3);
}

TEST_F(BufferedOpChain, ResetDiscardsPendingInputAndAllowsReuseAfterEos) {
    auto *const buffer = add<Buffer>("Buffer");
    auto *const sink = add<Sink>("Sink");
    ASSERT_TRUE(chain.bind());
    ASSERT_TRUE(push({100}));
    chain.resetBufferedStages();
    ASSERT_TRUE(push({1, 2}));
    EXPECT_EQ(sink->seen, (std::vector<float>{3}));
    const auto finished = chain.finishBufferedStages(context);
    ASSERT_TRUE(finished);
    EXPECT_FALSE(*finished);
    chain.resetBufferedStages();
    EXPECT_FALSE(buffer->finished);
    ASSERT_TRUE(push({3, 4}));
    EXPECT_EQ(sink->seen, (std::vector<float>{3, 7}));
}

TEST_F(BufferedOpChain, PropagatesErrorsAndRejectsInvalidDrainSignals) {
    auto *const buffer = add<Buffer>("Buffer");
    auto *const sink = add<Sink>("Sink");
    ASSERT_TRUE(chain.bind());
    buffer->failDrain = true;
    EXPECT_FALSE(push({1, 2}));
    EXPECT_TRUE(sink->seen.empty());
    chain.resetBufferedStages();
    buffer->failDrain = false;
    buffer->invalidSignal = true;
    EXPECT_FALSE(push({1, 2}));
    chain.resetBufferedStages();
    buffer->invalidSignal = false;
    sink->fail = true;
    EXPECT_FALSE(push({1, 2}));
    chain.resetBufferedStages();
    ASSERT_TRUE(push({3}));
    EXPECT_FALSE(chain.finishBufferedStages(context));
}

TEST_F(BufferedOpChain, AbortedPrefixDoesNotFeedBuffersAndLoopsAreRejected) {
    auto *const prefix = add<Pass>("Pass");
    auto *const buffer = add<Buffer>("Buffer");
    add<Sink>("Sink");
    ASSERT_TRUE(chain.bind());
    prefix->abort = true;
    ASSERT_TRUE(push({1, 2}));
    EXPECT_EQ(buffer->calls, 0);
    prefix->loopId = 1;
    EXPECT_FALSE(chain.bind());
}

TEST_F(BufferedOpChain, PlainChainsKeepTheirExistingExecution) {
    auto *const prefix = add<Pass>("Pass");
    auto *const sink = add<Sink>("Sink");
    ASSERT_TRUE(chain.bind());
    ASSERT_TRUE(push({4}));
    const auto finished = chain.finishBufferedStages(context);
    ASSERT_TRUE(finished);
    EXPECT_FALSE(*finished);
    ASSERT_TRUE(push({5}));
    EXPECT_EQ(prefix->calls, 2);
    EXPECT_EQ(sink->seen, (std::vector<float>{4, 5}));
}
} // namespace
