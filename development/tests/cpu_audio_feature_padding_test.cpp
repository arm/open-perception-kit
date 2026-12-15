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

#include "preproc/CpuAudioFeaturePadding.h"

#include <algorithm>
#include <array>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {
using opk::stdop::preproc::CpuAudioFeaturePadding;

TEST(CpuAudioFeaturePadding, PreservesFeaturesAndPadsWholeFrames) {
    const CpuAudioFeaturePadding padding(128, 8);
    // Reuse storage across full, partial, already aligned and single-frame inputs.
    std::vector<float> destination(104 * 128, -1.0f);
    for (const auto &[validFrames, paddedFrames] :
         {std::pair{100, 104}, std::pair{37, 40}, std::pair{8, 8}, std::pair{1, 8}}) {
        std::vector<float> source(validFrames * 128);
        std::iota(source.begin(), source.end(), 1.0f);
        const auto original = source;
        const auto previousDestination = destination;
        const auto result = padding.process(source, destination);
        ASSERT_TRUE(result) << result.error().info;
        EXPECT_EQ(*result, static_cast<size_t>(paddedFrames));
        EXPECT_TRUE(std::equal(source.begin(), source.end(), destination.begin()));
        EXPECT_TRUE(std::all_of(destination.begin() + source.size(),
                                destination.begin() + paddedFrames * 128,
                                [](const float value) { return value == 0.0f; }));
        EXPECT_TRUE(std::equal(destination.begin() + paddedFrames * 128, destination.end(),
                               previousDestination.begin() + paddedFrames * 128));
        EXPECT_EQ(source, original);
    }
}

TEST(CpuAudioFeaturePadding, SupportsOtherFeatureWidthsAndFrameMultiples) {
    const CpuAudioFeaturePadding padding(2, 3);
    const std::array<float, 4> source{1.0f, 2.0f, 3.0f, 4.0f};
    std::array<float, 6> destination;
    destination.fill(-1.0f);
    const auto result = padding.process(source, destination);
    ASSERT_TRUE(result);
    EXPECT_EQ(*result, 3);
    EXPECT_EQ(destination, (std::array<float, 6>{1, 2, 3, 4, 0, 0}));
}

TEST(CpuAudioFeaturePadding, RejectsInsufficientStorageBeforeWriting) {
    const CpuAudioFeaturePadding padding(128, 8);
    const std::vector<float> source(37 * 128, 1.0f);
    for (const size_t capacity : {size_t{0}, size_t{36 * 128}, size_t{37 * 128}, size_t{40 * 128 - 1}}) {
        std::vector<float> destination(capacity, -1.0f);
        const auto original = destination;
        EXPECT_FALSE(padding.process(source, destination));
        EXPECT_EQ(destination, original);
    }
}

TEST(CpuAudioFeaturePadding, RejectsInvalidDimensionsAndIncompleteFrames) {
    const std::array<float, 4> source{1, 2, 3, 4};
    std::array<float, 8> destination;
    destination.fill(-1.0f);
    const auto original = destination;
    EXPECT_FALSE(CpuAudioFeaturePadding(0, 8).process(source, destination));
    EXPECT_FALSE(CpuAudioFeaturePadding(2, 0).process(source, destination));
    EXPECT_FALSE(CpuAudioFeaturePadding(3, 8).process(source, destination));
    EXPECT_FALSE(CpuAudioFeaturePadding(2, 8).process({}, destination));
    EXPECT_FALSE(CpuAudioFeaturePadding(2, std::numeric_limits<size_t>::max())
                     .process(source, destination));
    EXPECT_EQ(destination, original);
}
TEST(CpuAudioFeaturePadding, CopiesSplitFramesBeforeAddingPadding) {
    const CpuAudioFeaturePadding padding(2, 4);
    const std::array<float, 4> first{1, 2, 3, 4};
    const std::array<float, 2> second{5, 6};
    std::array<float, 8> output{};
    const auto result = padding.process(first, second, output);
    ASSERT_TRUE(result);
    EXPECT_EQ(*result, 4);
    EXPECT_EQ(output, (std::array<float, 8>{1, 2, 3, 4, 5, 6, 0, 0}));
    const auto original = output;
    EXPECT_FALSE(padding.process(std::span(first).first(3), second, output));
    EXPECT_EQ(output, original);
    ASSERT_TRUE(padding.process({}, second, output));
    EXPECT_EQ(output, (std::array<float, 8>{5, 6, 0, 0, 0, 0, 0, 0}));
}

} // namespace
