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
#include "open_perception_kit.h"
#include "opk/FrameResults.h"
#include "opk/Types.h"
#include <cmath>
#include <memory>

namespace opk::audio_results {
template <typename Result> bool validWindow(const Result &value) noexcept {
    if (value.window_end_sample <= value.window_start_sample)
        return false;
    if (!value.window_start_ts_ns)
        return !value.window_end_ts_ns;
    return value.window_end_ts_ns && *value.window_end_ts_ns > *value.window_start_ts_ns;
}
inline bool valid(const open_perception_kit::metadata::AudioWindowT &value) noexcept {
    return value.object && value.object->id != 0 && !value.source_id.empty() &&
           !value.session_id.empty() && value.segment_index > 0 && value.sample_rate_hz > 0 &&
           validWindow(value);
}

inline std::unique_ptr<open_perception_kit::metadata::AudioWindowT>
makeWindow(const opk::AudioInferenceMetadata &audio) {
    auto window = std::make_unique<open_perception_kit::metadata::AudioWindowT>();
    window->object = open_perception_kit::makeObjectMeta();
    window->source_id = audio.sourceId;
    window->session_id = audio.sessionId;
    window->segment_index = audio.segmentIndex;
    window->sample_rate_hz = audio.sampleRateHz;
    window->window_start_sample = audio.windowStartSample;
    window->window_end_sample = audio.windowEndSample;
    window->window_start_ts_ns = audio.windowStartTimestampNs;
    window->window_end_ts_ns = audio.windowEndTimestampNs;
    window->discontinuity = audio.discontinuity;
    if (!valid(*window))
        return nullptr;
    return window;
}

inline const open_perception_kit::metadata::AudioWindowT *
findWindow(const open_perception_kit::FrameResults &results, const uint64_t id) {
    const open_perception_kit::metadata::AudioWindowT *found = nullptr;
    size_t matches = 0;
    if (id == 0)
        return nullptr;
    results.for_each<open_perception_kit::metadata::AudioWindowsT>([&](const auto &payload) {
        for (const auto &window : payload.windows) {
            if (window && window->object && window->object->id == id) {
                found = window.get();
                ++matches;
            }
        }
    });
    const auto count = [&](const auto &items) {
        for (const auto &item : items)
            if (item && item->object && item->object->id == id)
                ++matches;
    };
    results.for_each<open_perception_kit::metadata::BoxDetectionsT>(
        [&](const auto &payload) { count(payload.detections); });
    results.for_each<open_perception_kit::metadata::ObjectTracksT>(
        [&](const auto &payload) { count(payload.tracks); });
    results.for_each<open_perception_kit::metadata::FrameContextT>([&](const auto &payload) {
        if (payload.video && payload.video->object && payload.video->object->id == id)
            ++matches;
        if (payload.audio && payload.audio->object && payload.audio->object->id == id)
            ++matches;
    });
    return matches == 1 && found && valid(*found) ? found : nullptr;
}
inline bool valid(const open_perception_kit::metadata::VoiceActivityDetectionT &value) noexcept {
    return validWindow(value) && value.speech_active.has_value() && value.speech_probability &&
           std::isfinite(*value.speech_probability) && *value.speech_probability >= 0 &&
           *value.speech_probability <= 1;
}
inline bool valid(const open_perception_kit::metadata::TurnDetectionT &value) noexcept {
    return validWindow(value) && value.turn_complete.has_value() && value.turn_probability &&
           std::isfinite(*value.turn_probability) && *value.turn_probability >= 0 &&
           *value.turn_probability <= 1;
}
inline bool valid(const open_perception_kit::metadata::PitchEstimateT &value) noexcept {
    if (!validWindow(value) || !value.voiced.has_value())
        return false;
    if (value.periodicity &&
        (!std::isfinite(*value.periodicity) || *value.periodicity < 0 || *value.periodicity > 1))
        return false;
    if (!*value.voiced)
        return !value.frequency_hz.has_value();
    return value.frequency_hz && std::isfinite(*value.frequency_hz) && *value.frequency_hz > 0;
}
} // namespace opk::audio_results
