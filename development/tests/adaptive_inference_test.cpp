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
    headroom(const guint window, const guint64 fps = 24, const guint inferenceMs = 32) {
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
    EXPECT_EQ(settings.maxN, 8u);
    EXPECT_EQ(settings.manualN, 0u);
    EXPECT_EQ(policy.currentN(), 1u);
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_FALSE(policy.skipFrame());

    policy.enabled = false;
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
    EXPECT_FALSE(policy.controlsCadence());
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

TEST_F(AdaptiveInferenceTest, OneInFlightInferenceCanRaiseStrideRepeatedly) {
    policy.beginInference(start);
    EXPECT_FALSE(sample(0, 0));
    ASSERT_EQ(policy.observe({0, boundary(1), boundary(2)}, boundary(2) + 10 * GST_MSECOND),
              Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 2u);

    EXPECT_FALSE(sample(2, 0)); // The window started before the stride change.
    EXPECT_FALSE(sample(3, 0));
    EXPECT_EQ(sample(4, 0), Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 3u);
    EXPECT_FALSE(sample(5, 0));
    EXPECT_EQ(sample(6, 0), Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 4u);
}

TEST_F(AdaptiveInferenceTest, CompletedInferenceAcrossStrideChangeCountsInLateWindows) {
    EXPECT_FALSE(overloaded(0));
    policy.beginInference(boundary(1));
    ASSERT_EQ(sample(1, 0), Adjustment::SustainedPressure);

    policy.finishInference(boundary(3) + 800 * GST_MSECOND);
    const auto deliveredAt = boundary(4) + 50 * GST_MSECOND;
    EXPECT_FALSE(policy.observe({0, boundary(2), boundary(3)}, deliveredAt));
    EXPECT_EQ(policy.observe({0, boundary(3), boundary(4)}, deliveredAt),
              Adjustment::SustainedPressure); // Exactly 800 ms.
    EXPECT_EQ(policy.currentN(), 3u);
    EXPECT_FALSE(sample(5, 0));
    EXPECT_FALSE(sample(6, 0));
    EXPECT_EQ(policy.currentN(), 3u);
}

TEST_F(AdaptiveInferenceTest, CompletedInferenceAcrossStrideChangeStopsAtFinish) {
    EXPECT_FALSE(overloaded(0));
    policy.beginInference(boundary(1));
    ASSERT_EQ(sample(1, 0), Adjustment::SustainedPressure);
    EXPECT_FALSE(sample(2, 0));

    policy.finishInference(boundary(3) + 799 * GST_MSECOND);
    EXPECT_FALSE(policy.observe({0, boundary(3), boundary(4)}, boundary(4) + 50 * GST_MSECOND));
    EXPECT_FALSE(sample(4, 0));
    EXPECT_FALSE(sample(5, 0));
    EXPECT_EQ(policy.currentN(), 2u);
}

TEST_F(AdaptiveInferenceTest, ResetPreventsOldInferenceFromRestoringOccupancy) {
    EXPECT_FALSE(overloaded(0));
    policy.beginInference(boundary(1));
    ASSERT_EQ(sample(1, 0), Adjustment::SustainedPressure);

    policy.reset(boundary(3));
    EXPECT_FALSE(sample(3, 0));
    policy.finishInference(boundary(5));
    EXPECT_FALSE(sample(4, 0));
    EXPECT_FALSE(overloaded(5));
    EXPECT_EQ(policy.currentN(), 1u);
}

TEST_F(AdaptiveInferenceTest, RecoveryRequiresThreeWindowsWithinEightyPercentBudget) {
    policy.targetFps = 25.0;
    reachStrideTwo();
    constexpr auto budget = 32 * GST_MSECOND; // 80% of the 40 ms frame budget.
    for (guint window = 2; window < 7; ++window) {
        const auto cost = budget + (window == 4 ? 1 : 0);
        frame(boundary(window), GST_MSECOND, cost - GST_MSECOND);
        EXPECT_FALSE(sample(window, 25));
        EXPECT_EQ(policy.currentN(), 2u);
    }
    frame(boundary(7), GST_MSECOND, budget - GST_MSECOND);
    EXPECT_EQ(sample(7, 25), Adjustment::TrialStarted);
    EXPECT_EQ(policy.currentN(), 1u);
}

TEST_F(AdaptiveInferenceTest, RecoveryUsesIncrementalInferenceAndAllFrameOverhead) {
    EXPECT_FALSE(overloaded(0));
    EXPECT_EQ(overloaded(1), Adjustment::SustainedPressure);
    EXPECT_FALSE(overloaded(2));
    EXPECT_EQ(overloaded(3), Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 3u);

    // At N=2, projected cost is 33 ms with 8 ms of overhead on the skipped
    // frame and 34 ms with 10 ms. At 24 FPS the 80% budget is about 33.3 ms.
    for (guint window = 4; window < 7; ++window) {
        frame(boundary(window), 4 * GST_MSECOND, 54 * GST_MSECOND);
        frame(boundary(window) + 100 * GST_MSECOND, (window == 6 ? 10 : 8) * GST_MSECOND);
        EXPECT_FALSE(sample(window, 24));
    }
    EXPECT_FALSE(headroom(7, 23));
    EXPECT_FALSE(headroom(8));
    EXPECT_FALSE(headroom(9));
    EXPECT_FALSE(sample(10, 24)); // No completed inference in this window.
    EXPECT_FALSE(headroom(11));
    EXPECT_FALSE(headroom(12));
    EXPECT_EQ(headroom(13), Adjustment::TrialStarted);
    for (guint window = 14; window < 17; ++window)
        EXPECT_FALSE(sample(window, 24));
    EXPECT_EQ(policy.currentN(), 2u);
    startTrial(17);
    EXPECT_EQ(policy.currentN(), 1u);
}

TEST_F(AdaptiveInferenceTest, FailedTrialHoldsStrideWithSteadyCapacity) {
    failTrial(); // The trial misses target without local inference pressure.
    EXPECT_FALSE(policy.frozen());
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_TRUE(policy.skipFrame());
    for (guint window = 7; window < 17; ++window)
        EXPECT_FALSE(headroom(window));
    EXPECT_EQ(policy.currentN(), 2u);
}

TEST_F(AdaptiveInferenceTest, SuccessClearsTheFailedBaselineAndKeepsTheRollbackCount) {
    failTrial();
    EXPECT_FALSE(headroom(7, 24, 29)); // Under budget, less than 10% cheaper.
    EXPECT_FALSE(headroom(8, 24, 28));
    EXPECT_FALSE(headroom(9, 24, 28));
    EXPECT_EQ(headroom(10, 24, 28), Adjustment::TrialStarted);
    for (guint window = 11; window < 14; ++window)
        EXPECT_FALSE(sample(window, 24));
    EXPECT_EQ(policy.currentN(), 1u);

    reachStrideTwo(14);
    startTrial(16); // Success cleared the failed 2 -> 1 transition.
    EXPECT_FALSE(sample(19, 23));
    EXPECT_EQ(sample(20, 23), Adjustment::TrialBelowTarget);
    EXPECT_EQ(policy.currentN(), 2u);
    EXPECT_TRUE(policy.frozen());
}

TEST_F(AdaptiveInferenceTest, RetryUsesMeanProjectedCostAndIgnoresHigherThroughput) {
    reachStrideTwo();
    EXPECT_FALSE(headroom(2, 24, 26));
    EXPECT_FALSE(headroom(3, 25, 31));
    EXPECT_EQ(headroom(4, 26), Adjustment::TrialStarted);
    EXPECT_FALSE(sample(5, 23));
    EXPECT_EQ(sample(6, 23), Adjustment::TrialBelowTarget);

    for (guint window = 7; window < 10; ++window)
        EXPECT_FALSE(headroom(window, 30));
    // The mean is about 30.67 ms. 28 ms is less than 10% cheaper.
    for (guint window = 10; window < 13; ++window)
        EXPECT_FALSE(headroom(window, 30, 27));
    EXPECT_FALSE(headroom(13, 24, 26));
    EXPECT_FALSE(headroom(14, 24, 26));
    EXPECT_EQ(headroom(15, 24, 26), Adjustment::TrialStarted);
}

TEST_F(AdaptiveInferenceTest, RetryNeedsThreeConsecutiveCheaperWindows) {
    failTrial();
    EXPECT_FALSE(headroom(7, 24, 28));
    EXPECT_FALSE(headroom(8, 24, 28));
    EXPECT_FALSE(headroom(9, 30));
    EXPECT_FALSE(headroom(10, 24, 28));
    EXPECT_FALSE(headroom(11, 23, 28));
    EXPECT_FALSE(headroom(12, 24, 28));
    EXPECT_FALSE(headroom(13, 24, 28));
    EXPECT_EQ(headroom(14, 24, 28), Adjustment::TrialStarted);
}

TEST_F(AdaptiveInferenceTest, MissingAndStaleSamplesBreakTrialStreaks) {
    reachStrideTwo();
    EXPECT_FALSE(headroom(2));
    EXPECT_FALSE(policy.observe({24, boundary(3), boundary(4)}, boundary(6)));
    frame(boundary(4), GST_MSECOND, 32 * GST_MSECOND);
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

TEST_F(AdaptiveInferenceTest, FailureRecordsSurviveOtherStrideChanges) {
    failTrial();
    EXPECT_FALSE(overloaded(7));
    EXPECT_EQ(overloaded(8), Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 3u);
    startTrial(9);
    for (guint window = 12; window < 15; ++window)
        EXPECT_FALSE(sample(window, 24));
    for (guint window = 15; window < 19; ++window)
        EXPECT_FALSE(headroom(window)); // 2 -> 1 still has its own failure record.

    EXPECT_FALSE(headroom(19, 24, 28));
    EXPECT_FALSE(headroom(20, 24, 28));
    EXPECT_EQ(headroom(21, 24, 28), Adjustment::TrialStarted);
}

TEST_F(AdaptiveInferenceTest, SecondRollbackAtADifferentStrideFreezesBothDirections) {
    failTrial();
    EXPECT_FALSE(overloaded(7));
    EXPECT_EQ(overloaded(8), Adjustment::SustainedPressure);
    EXPECT_EQ(policy.currentN(), 3u);
    startTrial(9); // A first trial at stride 3 uses the standard entry gate.
    for (guint window = 12; window < 17; ++window)
        EXPECT_FALSE(sample(window, window % 2 == 0 ? 24 : 23));
    EXPECT_EQ(sample(17, 23), Adjustment::TrialInconclusive);
    EXPECT_TRUE(policy.frozen());
    EXPECT_FALSE(policy.automatic());
    EXPECT_EQ(policy.currentN(), 3u);
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_TRUE(policy.skipFrame());
    EXPECT_TRUE(policy.skipFrame());
    EXPECT_FALSE(policy.skipFrame());

    EXPECT_FALSE(overloaded(18));
    EXPECT_FALSE(overloaded(19));
    for (guint window = 20; window < 24; ++window)
        EXPECT_FALSE(headroom(window, 24, 20));
    EXPECT_EQ(policy.currentN(), 3u);

    policy.reset(boundary(24));
    EXPECT_FALSE(policy.frozen());
    EXPECT_TRUE(policy.automatic());
    EXPECT_EQ(policy.currentN(), 1u);
    reachStrideTwo(24);
    startTrial(26);
}

TEST_F(AdaptiveInferenceTest, ManualModeWorksAfterFreezeAndRestartsAutomaticCadence) {
    failTrial();
    EXPECT_FALSE(headroom(7, 24, 28));
    EXPECT_FALSE(headroom(8, 24, 28));
    EXPECT_EQ(headroom(9, 24, 28), Adjustment::TrialStarted);
    EXPECT_FALSE(sample(10, 23));
    EXPECT_EQ(sample(11, 23), Adjustment::TrialBelowTarget);
    EXPECT_TRUE(policy.frozen());

    policy.reset(boundary(12));
    policy.manualN = 4;
    EXPECT_EQ(policy.currentN(), 4u);
    EXPECT_FALSE(policy.skipFrame());
    for (guint frame = 0; frame < 3; ++frame)
        EXPECT_TRUE(policy.skipFrame());
    EXPECT_FALSE(policy.skipFrame());
    EXPECT_FALSE(overloaded(12));
    EXPECT_FALSE(overloaded(13));
    EXPECT_EQ(policy.currentN(), 4u);

    policy.reset(boundary(14));
    policy.manualN = 0;
    EXPECT_FALSE(policy.frozen());
    EXPECT_EQ(policy.currentN(), 1u);
    reachStrideTwo(14);
    startTrial(16);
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
