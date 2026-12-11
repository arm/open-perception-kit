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

#include "preproc/CpuPcmPadding.h"

#include <array>
#include <limits>

#include <gtest/gtest.h>

namespace {

using opk::stdop::preproc::CpuPcmPadding;

TEST(CpuPcmPadding, ZerosEdgesAndPreservesMiddle) {
    const CpuPcmPadding padding(2, 1);
    std::array<float, 6> output{9.0f, 9.0f, 0.5f, -0.25f, 1.0f, 9.0f};
    const std::array<float, 6> expected{0.0f, 0.0f, 0.5f, -0.25f, 1.0f, 0.0f};

    ASSERT_TRUE(padding.process(output));
    EXPECT_EQ(output, expected);
}

TEST(CpuPcmPadding, SupportsZeroAndOneSidedPadding) {
    const std::array<float, 3> samples{1.0f, 2.0f, 3.0f};
    auto output = samples;
    ASSERT_TRUE(CpuPcmPadding(0, 0).process(output));
    EXPECT_EQ(output, samples);

    ASSERT_TRUE(CpuPcmPadding(1, 0).process(output));
    EXPECT_EQ(output, (std::array<float, 3>{0.0f, 2.0f, 3.0f}));

    output = samples;
    ASSERT_TRUE(CpuPcmPadding(0, 1).process(output));
    EXPECT_EQ(output, (std::array<float, 3>{1.0f, 2.0f, 0.0f}));
}

TEST(CpuPcmPadding, AllowsEmptyMiddleAndEmptyDestination) {
    std::array<float, 3> output{1.0f, 2.0f, 3.0f};
    ASSERT_TRUE(CpuPcmPadding(1, 2).process(output));
    EXPECT_EQ(output, (std::array<float, 3>{}));

    EXPECT_TRUE(CpuPcmPadding(0, 0).process({}));
    EXPECT_FALSE(CpuPcmPadding(1, 0).process({}));
    EXPECT_FALSE(CpuPcmPadding(0, 1).process({}));
}

TEST(CpuPcmPadding, RejectsOversizedPaddingWithoutWriting) {
    const std::array<float, 3> samples{1.0f, 2.0f, 3.0f};
    auto output = samples;

    EXPECT_FALSE(CpuPcmPadding(4, 0).process(output));
    EXPECT_EQ(output, samples);
    EXPECT_FALSE(CpuPcmPadding(2, 2).process(output));
    EXPECT_EQ(output, samples);
    EXPECT_FALSE(CpuPcmPadding(1, std::numeric_limits<size_t>::max()).process(output));
    EXPECT_EQ(output, samples);
}

} // namespace
