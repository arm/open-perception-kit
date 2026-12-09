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

#pragma once

#include <algorithm>
#include <deque>
#include <optional>
#include <unordered_map>

#include "gst/VideoInputFpsEvent.h"

namespace opk {

// Access is serialized by the opkinfer object lock. All times use the same
// monotonic clock as the raw video input measurements at opksink.
class AdaptiveInference {
  public:
    static constexpr double defaultTargetFps = 24.0;
    static constexpr guint defaultMaxN = 8;

    bool enabled = false;
    double targetFps = defaultTargetFps;
    guint maxN = defaultMaxN;
    guint manualN = 0;

    enum class Adjustment { SustainedPressure, TrialStarted, TrialBelowTarget, TrialInconclusive };

    bool automatic() const {
        return enabled && manualN == 0;
    }

    guint currentN() const {
        return !enabled ? 1 : (manualN != 0 ? manualN : stride_);
    }

    void reset(const GstClockTime now) {
        trial_.reset();
        failedTransitions_.clear();
        changeStride(1, now);
    }

    bool skipFrame() {
        if (framesToSkip_ != 0) {
            --framesToSkip_;
            return true;
        }
        framesToSkip_ = currentN() - 1;
        return false;
    }

    void beginInference(const GstClockTime now) {
        inferenceStartedAt_ = now;
    }

    // Called once for each completed frame, including cadence skips. Inference
    // cost includes the work incurred only on selected frames.
    void finishFrame(const GstClockTime start, const GstClockTime end) {
        frames_.push_back({start, inferenceStartedAt_, end});
        inferenceStartedAt_ = GST_CLOCK_TIME_NONE;
        trimHistory(end);
    }

    std::optional<Adjustment> observe(const video_input_fps::Sample &sample,
                                      const GstClockTime now) {
        if (!automatic() || sample.end <= sample.start ||
            sample.end - sample.start != video_input_fps::windowDuration || sample.end > now ||
            now - sample.end >= video_input_fps::maxSampleAge || sample.start < epoch_ ||
            sample.start < lastSampleEnd_)
            return std::nullopt;

        if (sample.start != lastSampleEnd_) {
            clearStreaks();
            if (trial_)
                trial_->windows = {};
        }
        lastSampleEnd_ = sample.end;
        trimHistory(now);
        const double fps = sample.fps();
        if (trial_)
            return evaluateTrial(fps, now);

        const auto work = windowWork(sample);
        if (fps < targetFps && stride_ < maxN && work.occupied >= pressureBudget) {
            throughputRecovery_ = {};
            costRecovery_ = {};
            if (++pressureWindows_ == 2) {
                changeStride(stride_ + 1, now);
                return Adjustment::SustainedPressure;
            }
            return std::nullopt;
        }

        pressureWindows_ = 0;
        return considerTrial(fps, work, now);
    }

  private:
    struct Frame {
        GstClockTime start;
        // GST_CLOCK_TIME_NONE marks a frame where inference was skipped.
        GstClockTime inferenceStart;
        GstClockTime end;
    };

    struct WindowWork {
        // Inference time overlapping the window, including in-flight work.
        GstClockTime occupied = 0;

        // The remaining totals use only frames entirely within the window.
        GstClockTime inference = 0;
        // Pre-inference work, or all local work on a skipped frame.
        GstClockTime overhead = 0;
        // Count of frames that ran inference and count of all frames.
        guint64 inferences = 0;
        guint64 frames = 0;
    };

    struct Capacity {
        double fps = 0.0;
        // Estimated nanoseconds per video frame at the next lower stride.
        double projectedCost = 0.0;
    };

    struct RecoveryStreak {
        // One contribution per consecutive qualifying window.
        guint count = 0;
        Capacity sum;

        void observe(const Capacity &capacity, const bool qualifies) {
            if (!qualifies) {
                *this = {};
                return;
            }
            ++count;
            sum.fps += capacity.fps;
            sum.projectedCost += capacity.projectedCost;
        }

        Capacity mean() const {
            return {sum.fps / count, sum.projectedCost / count};
        }
    };

    struct Trial {
        guint startingStride;
        // Mean sink FPS and projected cost from the qualifying streak.
        Capacity baseline;
        // Counts restart after a gap in valid samples.
        struct {
            guint total = 0;
            guint atTarget = 0;
            guint belowTarget = 0;
        } windows{};
    };

    static constexpr auto historyDuration =
        video_input_fps::maxSampleAge + video_input_fps::windowDuration;
    static constexpr auto pressureBudget = 8 * video_input_fps::windowDuration / 10;
    // Time allowance per second. Divide by target FPS for the per-frame ceiling.
    static constexpr double recoveryBudget = 0.9 * GST_SECOND;
    static constexpr guint recoveryWindows = 3;
    static constexpr guint trialFailureWindows = 2;
    static constexpr guint trialMaxWindows = 6;
    static constexpr double retryThroughputFactor = 1.05;
    static constexpr double retryCostFactor = 0.9;

    // Earliest window start allowed after a stride change or reset.
    GstClockTime epoch_ = 0;
    // End of the last accepted window, used to detect overlaps and gaps.
    GstClockTime lastSampleEnd_ = 0;
    GstClockTime inferenceStartedAt_ = GST_CLOCK_TIME_NONE;
    std::deque<Frame> frames_;
    guint stride_ = 1;
    guint framesToSkip_ = 0;
    guint pressureWindows_ = 0;
    // Qualifying windows for the first trial or a retry based on higher sink FPS.
    RecoveryStreak throughputRecovery_;
    // Qualifying windows for a retry based on lower projected cost.
    RecoveryStreak costRecovery_;
    std::optional<Trial> trial_;
    // Failed trial baselines keyed by the stride at which the trial started.
    std::unordered_map<guint, Capacity> failedTransitions_;

    void clearStreaks() {
        pressureWindows_ = 0;
        throughputRecovery_ = {};
        costRecovery_ = {};
    }

    void changeStride(const guint stride, const GstClockTime now) {
        epoch_ = now;
        lastSampleEnd_ = 0;
        inferenceStartedAt_ = GST_CLOCK_TIME_NONE;
        frames_.clear();
        stride_ = stride;
        framesToSkip_ = 0;
        clearStreaks();
    }

    std::optional<Adjustment>
    considerTrial(const double fps, const WindowWork &work, const GstClockTime now) {
        if (stride_ == 1 || fps < targetFps || work.inferences == 0) {
            throughputRecovery_ = {};
            costRecovery_ = {};
            return std::nullopt;
        }

        const double meanOverhead = static_cast<double>(work.overhead) / work.frames;
        const double meanInference = static_cast<double>(work.inference) / work.inferences;
        const Capacity capacity{fps, meanOverhead + meanInference / (stride_ - 1)};
        const bool hasHeadroom = capacity.projectedCost <= recoveryBudget / targetFps;
        const auto failed = failedTransitions_.find(stride_);
        const bool failedBefore = failed != failedTransitions_.end();
        // Independent streaks let either signal qualify without mixing windows
        // that improved only throughput with windows that improved only cost.
        throughputRecovery_.observe(
            capacity,
            hasHeadroom && (!failedBefore || fps >= retryThroughputFactor * failed->second.fps));
        costRecovery_.observe(capacity,
                              hasHeadroom && failedBefore &&
                                  capacity.projectedCost <=
                                      retryCostFactor * failed->second.projectedCost);
        if (throughputRecovery_.count < recoveryWindows && costRecovery_.count < recoveryWindows)
            return std::nullopt;

        const auto &recovery =
            throughputRecovery_.count == recoveryWindows ? throughputRecovery_ : costRecovery_;
        trial_ = Trial{stride_, recovery.mean()};
        changeStride(stride_ - 1, now);
        return Adjustment::TrialStarted;
    }

    std::optional<Adjustment> evaluateTrial(const double fps, const GstClockTime now) {
        const bool atTarget = fps >= targetFps;
        auto &windows = trial_->windows;
        ++windows.total;
        windows.atTarget = atTarget ? windows.atTarget + 1 : 0;
        windows.belowTarget = atTarget ? 0 : windows.belowTarget + 1;

        if (windows.atTarget == recoveryWindows) {
            failedTransitions_.erase(trial_->startingStride);
            trial_.reset();
            return std::nullopt;
        }

        const bool belowTarget = windows.belowTarget == trialFailureWindows;
        if (!belowTarget && windows.total < trialMaxWindows)
            return std::nullopt;

        const guint startingStride = trial_->startingStride;
        failedTransitions_.insert_or_assign(startingStride, trial_->baseline);
        trial_.reset();
        changeStride(startingStride, now);
        return belowTarget ? Adjustment::TrialBelowTarget : Adjustment::TrialInconclusive;
    }

    void trimHistory(const GstClockTime now) {
        const auto oldest = now > historyDuration ? now - historyDuration : 0;
        while (!frames_.empty() && frames_.front().end <= oldest)
            frames_.pop_front();
    }

    WindowWork windowWork(const video_input_fps::Sample &sample) const {
        WindowWork work;
        for (const auto &frame : frames_) {
            if (frame.start >= sample.end)
                break;

            const bool inferred = GST_CLOCK_TIME_IS_VALID(frame.inferenceStart);
            if (inferred) {
                const auto start = std::max(frame.inferenceStart, sample.start);
                const auto end = std::min(frame.end, sample.end);
                if (start < end)
                    work.occupied += end - start;
            }

            // Use complete local frames for the means. Clipping a frame at a
            // window edge would underestimate the cost of running it again.
            if (frame.start < sample.start || frame.end > sample.end)
                continue;
            ++work.frames;
            work.overhead += (inferred ? frame.inferenceStart : frame.end) - frame.start;
            if (inferred) {
                ++work.inferences;
                work.inference += frame.end - frame.inferenceStart;
            }
        }
        if (GST_CLOCK_TIME_IS_VALID(inferenceStartedAt_) && inferenceStartedAt_ < sample.end)
            work.occupied += sample.end - std::max(inferenceStartedAt_, sample.start);
        return work;
    }
};

} // namespace opk
