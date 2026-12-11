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

#include <optional>

#include <gst/gst.h>

namespace opk::video_input_fps {

inline constexpr const char *eventName = "opk-video-input-fps";
inline constexpr GstClockTime windowDuration = GST_SECOND;
inline constexpr GstClockTime maxSampleAge = 2 * GST_SECOND;

struct Sample {
    guint64 buffers;
    GstClockTime start;
    GstClockTime end;

    double fps() const {
        return static_cast<double>(buffers) * GST_SECOND / (end - start);
    }
};

inline GstEvent *makeEvent(const Sample &sample) {
    return gst_event_new_custom(GST_EVENT_CUSTOM_UPSTREAM,
                                gst_structure_new(eventName,
                                                  "buffer-count",
                                                  G_TYPE_UINT64,
                                                  sample.buffers,
                                                  "window-start",
                                                  G_TYPE_UINT64,
                                                  sample.start,
                                                  "window-end",
                                                  G_TYPE_UINT64,
                                                  sample.end,
                                                  nullptr));
}

inline std::optional<Sample> readSample(const GstStructure *const structure) {
    Sample sample{};
    if (!gst_structure_get_uint64(structure, "buffer-count", &sample.buffers) ||
        !gst_structure_get_uint64(structure, "window-start", &sample.start) ||
        !gst_structure_get_uint64(structure, "window-end", &sample.end))
        return std::nullopt;
    return sample;
}

} // namespace opk::video_input_fps
