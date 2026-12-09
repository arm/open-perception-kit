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

#include "gst/VideoInputFpsEvent.h"

namespace opk {

// Access is serialized by the opkinfer object lock. All times use the same
// monotonic clock as the raw video input measurements at opksink.
class AdaptiveInference {
  public:
    static constexpr double defaultTargetFps = 24.0;
    static constexpr guint defaultMaxN = 4;

    bool enabled = false;
    double targetFps = defaultTargetFps;
    guint maxN = defaultMaxN;
    guint manualN = 0;

    enum class Adjustment { SustainedPressure, Recovery };

    bool automatic() const {
        return enabled && manualN == 0;
    }

    guint currentN() const {
        return !enabled ? 1 : (manualN != 0 ? manualN : stride_);
    }

    void reset(const GstClockTime now) {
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

        if (sample.start != lastSampleEnd_)
            pressureWindows_ = 0;
        lastSampleEnd_ = sample.end;
        trimHistory(now);

        const auto work = windowWork(sample);
        if (sample.fps() < targetFps && stride_ < maxN && work.occupied >= pressureBudget) {
            if (++pressureWindows_ == 2) {
                changeStride(stride_ + 1, now);
                return Adjustment::SustainedPressure;
            }
            return std::nullopt;
        }

        pressureWindows_ = 0;
        if (sample.fps() >= targetFps && stride_ > 1 && work.inferences != 0 && work.frames != 0) {
            const double meanOverhead = static_cast<double>(work.overhead) / work.frames;
            const double meanInference = static_cast<double>(work.inference) / work.inferences;
            const double projectedCost = meanOverhead + meanInference / (stride_ - 1);
            if (projectedCost <= recoveryBudget / targetFps) {
                changeStride(stride_ - 1, now);
                return Adjustment::Recovery;
            }
        }
        return std::nullopt;
    }

  private:
    struct Frame {
        GstClockTime start;
        GstClockTime inferenceStart;
        GstClockTime end;
    };

    struct WindowWork {
        GstClockTime occupied = 0;
        GstClockTime inference = 0;
        GstClockTime overhead = 0;
        guint64 inferences = 0;
        guint64 frames = 0;
    };

    static constexpr auto historyDuration =
        video_input_fps::maxSampleAge + video_input_fps::windowDuration;
    static constexpr auto pressureBudget = 8 * video_input_fps::windowDuration / 10;
    static constexpr double recoveryBudget = 0.9 * GST_SECOND;

    GstClockTime epoch_ = 0;
    GstClockTime lastSampleEnd_ = 0;
    GstClockTime inferenceStartedAt_ = GST_CLOCK_TIME_NONE;
    std::deque<Frame> frames_;
    guint stride_ = 1;
    guint framesToSkip_ = 0;
    guint pressureWindows_ = 0;

    void changeStride(const guint stride, const GstClockTime now) {
        epoch_ = now;
        lastSampleEnd_ = 0;
        inferenceStartedAt_ = GST_CLOCK_TIME_NONE;
        frames_.clear();
        stride_ = stride;
        framesToSkip_ = 0;
        pressureWindows_ = 0;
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
