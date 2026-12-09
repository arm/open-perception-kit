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

#include <gtest/gtest.h>

#include "../elements/opkinfer/AdaptiveInference.h"

namespace {

using Adjustment = opk::AdaptiveInference::Adjustment;

class AdaptiveInferenceTest : public testing::Test {
  protected:
    static constexpr GstClockTime start = 10 * GST_SECOND;
    opk::AdaptiveInference policy;

    void SetUp() override {
        policy.enabled = true;
        policy.reset(start);
    }

    static GstClockTime boundary(const guint window) {
        return start + window * GST_SECOND;
    }

    std::optional<Adjustment> sample(const guint window, const guint64 buffers) {
        return policy.observe({buffers, boundary(window), boundary(window + 1)},
                              boundary(window + 1));
    }

    void
    frame(const GstClockTime at, const GstClockTime overhead, const GstClockTime inference = 0) {
        if (inference != 0)
            policy.beginInference(at + overhead);
        policy.finishFrame(at, at + overhead + inference);
    }

    std::optional<Adjustment> overloaded(const guint window) {
        frame(boundary(window), 5 * GST_MSECOND, 800 * GST_MSECOND);
        return sample(window, 20);
    }
};

TEST_F(AdaptiveInferenceTest, DefaultsAndManualStride) {
    opk::AdaptiveInference settings;
    EXPECT_FALSE(settings.enabled);
    EXPECT_EQ(settings.targetFps, 24.0);
    EXPECT_EQ(settings.maxN, 4u);
    EXPECT_EQ(settings.manualN, 0u);
    EXPECT_EQ(policy.currentN(), 1u);
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_FALSE(policy.skipFrame());

    policy.manualN = 5;
    policy.reset(start);
    EXPECT_EQ(policy.currentN(), 5u);
    EXPECT_FALSE(policy.skipFrame());
    for (int i = 0; i < 4; ++i)
        EXPECT_TRUE(policy.skipFrame());
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_FALSE(sample(0, 20));

    policy.manualN = 0;
    policy.reset(boundary(1));
    EXPECT_EQ(policy.currentN(), 1u);
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_FALSE(policy.skipFrame());
}

TEST_F(AdaptiveInferenceTest, TransientDipAndSlowSourceDoNotIncreaseStride) {
    EXPECT_FALSE(overloaded(0));
    for (guint window = 1; window < 4; ++window) {
        frame(boundary(window), 850 * GST_MSECOND, 5 * GST_MSECOND);
        EXPECT_FALSE(sample(window, 15));
    }
    // Inference just below the threshold, even with nearly a full window of work.
    frame(boundary(4), 100 * GST_MSECOND, 799 * GST_MSECOND);
    EXPECT_FALSE(sample(4, 15));
    EXPECT_FALSE(overloaded(5));
    EXPECT_EQ(policy.currentN(), 1u);
    EXPECT_EQ(overloaded(6), Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 2u);
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_TRUE(policy.skipFrame());
    EXPECT_FALSE(policy.skipFrame());
}

TEST_F(AdaptiveInferenceTest, OccupancyUsesOnlyTheOverlapIncludingInFlightInference) {
    policy.beginInference(start + 200 * GST_MSECOND);
    EXPECT_FALSE(sample(0, 20)); // 800 ms of inference so far.
    policy.finishFrame(start, start + 1750 * GST_MSECOND);
    frame(start + 1800 * GST_MSECOND, 0, 50 * GST_MSECOND);
    EXPECT_EQ(sample(1, 20), Adjustment::SustainedPressure); // 800 ms again.
}

TEST_F(AdaptiveInferenceTest, RecoveryUsesIncrementalInferenceAndAllFrameOverhead) {
    EXPECT_FALSE(overloaded(0));
    EXPECT_EQ(overloaded(1), Adjustment::SustainedPressure);
    EXPECT_FALSE(overloaded(2));
    EXPECT_EQ(overloaded(3), Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 3u);

    // At N=2, projected cost = (4 + 12) / 2 + 60 / 2 = 38 ms.
    // The 90% budget at 24 FPS is 37.5 ms.
    frame(boundary(4), 4 * GST_MSECOND, 60 * GST_MSECOND);
    frame(boundary(4) + 100 * GST_MSECOND, 12 * GST_MSECOND);
    EXPECT_FALSE(sample(4, 24));
    frame(boundary(5), 4 * GST_MSECOND, 60 * GST_MSECOND);
    frame(boundary(5) + 100 * GST_MSECOND, 10 * GST_MSECOND);
    EXPECT_EQ(sample(5, 24), Adjustment::Recovery);

    frame(boundary(6), 4 * GST_MSECOND, 30 * GST_MSECOND);
    EXPECT_FALSE(sample(6, 23));
    EXPECT_FALSE(sample(7, 24)); // No completed inference in this window.
    frame(boundary(8), 4 * GST_MSECOND, 30 * GST_MSECOND);
    EXPECT_EQ(sample(8, 24), Adjustment::Recovery);
    frame(boundary(9), 4 * GST_MSECOND, 30 * GST_MSECOND);
    EXPECT_FALSE(sample(9, 30));
    EXPECT_EQ(policy.currentN(), 1u);
}

TEST_F(AdaptiveInferenceTest, StrideStopsAtConfiguredMaximum) {
    policy.maxN = 2;
    EXPECT_FALSE(overloaded(0));
    EXPECT_EQ(overloaded(1), Adjustment::SustainedPressure);
    EXPECT_FALSE(overloaded(2));
    EXPECT_FALSE(overloaded(3));
    EXPECT_EQ(policy.currentN(), 2u);
}

TEST_F(AdaptiveInferenceTest, RejectsStaleDuplicateOutOfOrderAndMissingWindows) {
    EXPECT_FALSE(overloaded(0));
    const auto secondEnd = boundary(2);
    frame(boundary(1), 0, 800 * GST_MSECOND);
    EXPECT_FALSE(policy.observe({20, boundary(1), secondEnd}, secondEnd - 1));
    EXPECT_FALSE(policy.observe({20, boundary(1), secondEnd}, secondEnd + 2 * GST_SECOND));
    EXPECT_FALSE(sample(0, 20)); // Duplicate cannot contribute a second window.
    EXPECT_EQ(policy.currentN(), 1u);
    EXPECT_FALSE(overloaded(3)); // Missing window breaks the streak.
    EXPECT_FALSE(sample(2, 20)); // Out of order cannot break or extend the streak.
    EXPECT_EQ(overloaded(4), Adjustment::SustainedPressure);
}

TEST_F(AdaptiveInferenceTest, ResetDropsInFlightWorkPartialWindowsAndCadencePhase) {
    EXPECT_FALSE(overloaded(0));
    EXPECT_EQ(overloaded(1), Adjustment::SustainedPressure);
    EXPECT_FALSE(policy.skipFrame());
    policy.beginInference(boundary(2));
    policy.reset(boundary(2) + 50 * GST_MSECOND);
    EXPECT_FALSE(sample(2, 20));
    EXPECT_EQ(policy.currentN(), 1u);
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_FALSE(policy.skipFrame());

    EXPECT_FALSE(sample(3, 20)); // Reset removed the in-flight inference.
    EXPECT_FALSE(overloaded(4));
    const auto end = boundary(6);
    frame(boundary(5), 0, 800 * GST_MSECOND);
    EXPECT_EQ(policy.observe({20, boundary(5), end}, end + 10 * GST_MSECOND),
              Adjustment::SustainedPressure);
    EXPECT_FALSE(overloaded(6)); // Overlaps the cadence change.
    EXPECT_FALSE(overloaded(7));
    EXPECT_EQ(policy.currentN(), 2u);
}

} // namespace
