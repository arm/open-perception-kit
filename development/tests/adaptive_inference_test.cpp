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

    std::optional<Adjustment>
    headroom(const guint window, const guint64 fps = 24, const guint inferenceMs = 36) {
        frame(boundary(window), GST_MSECOND, inferenceMs * GST_MSECOND);
        return sample(window, fps);
    }

    void reachStrideTwo(const guint firstWindow = 0) {
        EXPECT_FALSE(overloaded(firstWindow));
        EXPECT_EQ(overloaded(firstWindow + 1), Adjustment::SustainedPressure);
    }

    void startTrial(const guint firstWindow = 2) {
        EXPECT_FALSE(headroom(firstWindow));
        EXPECT_FALSE(headroom(firstWindow + 1));
        EXPECT_EQ(headroom(firstWindow + 2), Adjustment::TrialStarted);
    }

    void failTrial() {
        reachStrideTwo();
        startTrial();
        EXPECT_EQ(policy.currentN(), 1u);
        EXPECT_FALSE(sample(5, 23));
        EXPECT_EQ(sample(6, 23), Adjustment::TrialBelowTarget);
        EXPECT_EQ(policy.currentN(), 2u);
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
    EXPECT_FALSE(sample(5, 24));
    EXPECT_FALSE(headroom(6, 23));
    EXPECT_FALSE(headroom(7));
    EXPECT_FALSE(sample(8, 24)); // No completed inference in this window.
    EXPECT_FALSE(headroom(9));
    EXPECT_FALSE(headroom(10));
    EXPECT_EQ(headroom(11), Adjustment::TrialStarted);
    for (guint window = 12; window < 15; ++window)
        EXPECT_FALSE(sample(window, 24));
    EXPECT_EQ(policy.currentN(), 2u);
    startTrial(15);
    EXPECT_EQ(policy.currentN(), 1u);
}

TEST_F(AdaptiveInferenceTest, FailedTrialHoldsStrideWithSteadyCapacity) {
    failTrial(); // The trial misses target without local inference pressure.
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_TRUE(policy.skipFrame());
    for (guint window = 7; window < 17; ++window)
        EXPECT_FALSE(headroom(window));
    EXPECT_EQ(policy.currentN(), 2u);
}

TEST_F(AdaptiveInferenceTest, LowerInferenceCostAllowsRetryAtExactlyTargetFps) {
    failTrial();
    EXPECT_FALSE(headroom(7, 24, 35)); // Under budget, less than 10% cheaper.
    EXPECT_FALSE(headroom(8, 24, 32));
    EXPECT_FALSE(headroom(9, 24, 32));
    EXPECT_EQ(headroom(10, 24, 32), Adjustment::TrialStarted);
    for (guint window = 11; window < 14; ++window)
        EXPECT_FALSE(sample(window, 24));
    EXPECT_EQ(policy.currentN(), 1u);

    reachStrideTwo(14);
    startTrial(16); // Success cleared the failed 2 -> 1 transition.
}

TEST_F(AdaptiveInferenceTest, HigherSameStrideThroughputAllowsRetryAgainstMeanBaseline) {
    reachStrideTwo();
    EXPECT_FALSE(headroom(2, 24));
    EXPECT_FALSE(headroom(3, 25));
    EXPECT_EQ(headroom(4, 26), Adjustment::TrialStarted);
    EXPECT_FALSE(sample(5, 23));
    EXPECT_EQ(sample(6, 23), Adjustment::TrialBelowTarget);

    for (guint window = 7; window < 11; ++window)
        EXPECT_FALSE(headroom(window, 26)); // Only 4% above the 25 FPS baseline.
    EXPECT_FALSE(headroom(11, 27, 38));     // Throughput improved, projected cost exceeds budget.
    EXPECT_FALSE(headroom(12, 27));
    EXPECT_FALSE(headroom(13, 27));
    EXPECT_EQ(headroom(14, 27), Adjustment::TrialStarted);
}

TEST_F(AdaptiveInferenceTest, RetryNeedsThreeWindowsWithTheSameImprovement) {
    failTrial();
    EXPECT_FALSE(headroom(7, 26));
    EXPECT_FALSE(headroom(8, 26));
    EXPECT_FALSE(headroom(9));
    EXPECT_FALSE(headroom(10, 24, 32));
    EXPECT_FALSE(headroom(11, 26));
    EXPECT_FALSE(headroom(12, 24, 32));
    EXPECT_FALSE(headroom(13, 26));
    EXPECT_FALSE(headroom(14, 26, 32)); // Both signals improve in this window.
    EXPECT_FALSE(headroom(15, 24, 32));
    EXPECT_EQ(headroom(16, 24, 32), Adjustment::TrialStarted);
}

TEST_F(AdaptiveInferenceTest, MissingAndStaleSamplesBreakTrialStreaks) {
    reachStrideTwo();
    EXPECT_FALSE(headroom(2));
    EXPECT_FALSE(policy.observe({24, boundary(3), boundary(4)}, boundary(6)));
    frame(boundary(4), GST_MSECOND, 36 * GST_MSECOND);
    EXPECT_FALSE(policy.observe({24, boundary(4), boundary(5)}, boundary(6)));
    EXPECT_FALSE(headroom(5));
    EXPECT_EQ(headroom(6), Adjustment::TrialStarted);

    EXPECT_FALSE(sample(7, 22));
    EXPECT_FALSE(policy.observe({22, boundary(8), boundary(9)}, boundary(11)));
    EXPECT_FALSE(policy.observe({22, boundary(9), boundary(10)}, boundary(11)));
    EXPECT_FALSE(policy.observe({22, boundary(9), boundary(10)}, boundary(11))); // Duplicate.
    EXPECT_FALSE(sample(10, 24));
    EXPECT_FALSE(sample(11, 24));
    EXPECT_FALSE(sample(13, 24)); // Missing window prevents acceptance here.
    EXPECT_FALSE(sample(14, 23));
    EXPECT_EQ(sample(15, 23), Adjustment::TrialBelowTarget);
}

TEST_F(AdaptiveInferenceTest, InconclusiveTrialRollsBackAfterSixConsecutiveWindows) {
    reachStrideTwo();
    startTrial();
    EXPECT_FALSE(sample(5, 24));
    EXPECT_FALSE(sample(6, 23));
    for (guint window = 8; window < 13; ++window)
        EXPECT_FALSE(sample(window, window % 2 == 0 ? 24 : 23));
    EXPECT_EQ(sample(13, 23), Adjustment::TrialInconclusive);
    EXPECT_EQ(policy.currentN(), 2u);
}

TEST_F(AdaptiveInferenceTest, FailureRecordsSurviveOtherStrideChangesAndUpdateOnFailure) {
    failTrial();
    EXPECT_FALSE(overloaded(7));
    EXPECT_EQ(overloaded(8), Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 3u);
    startTrial(9);
    for (guint window = 12; window < 15; ++window)
        EXPECT_FALSE(sample(window, 24));
    for (guint window = 15; window < 19; ++window)
        EXPECT_FALSE(headroom(window)); // 2 -> 1 still has its own failure record.

    EXPECT_FALSE(headroom(19, 26));
    EXPECT_FALSE(headroom(20, 26));
    EXPECT_EQ(headroom(21, 26), Adjustment::TrialStarted);
    EXPECT_FALSE(sample(22, 23));
    EXPECT_EQ(sample(23, 23), Adjustment::TrialBelowTarget);
    for (guint window = 24; window < 28; ++window)
        EXPECT_FALSE(headroom(window, 26)); // The new failed baseline is 26 FPS.
    EXPECT_EQ(policy.currentN(), 2u);
}

TEST_F(AdaptiveInferenceTest, LifecycleResetClearsFailedTransitionsAndAnActiveTrial) {
    failTrial();
    policy.reset(boundary(7));
    reachStrideTwo(7);
    startTrial(9); // The original baseline qualifies again after reset.
    EXPECT_FALSE(sample(12, 23));
    policy.reset(boundary(13));
    EXPECT_FALSE(sample(13, 23));
    EXPECT_FALSE(sample(14, 23));
    EXPECT_EQ(policy.currentN(), 1u);
    reachStrideTwo(15);
    startTrial(17);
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
