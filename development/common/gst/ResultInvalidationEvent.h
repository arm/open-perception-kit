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
#include "gst/ResultRequirementEvent.h"
#include <algorithm>

namespace opk::result_invalidation_event {
inline constexpr const char *name = "opk-results-invalidated";
inline void append(std::vector<OutputReference> &outputs, const OutputReference &output) {
    if (!output.producerId.empty() && std::ranges::find(outputs, output) == outputs.end())
        outputs.push_back(output);
}
inline GstEvent *create(const std::vector<OutputReference> &outputs) {
    auto *const structure = gst_structure_new_empty(name);
    result_requirement_event::writeList(structure, "outputs", outputs);
    return gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, structure);
}
inline bool matches(const GstEvent *const event) {
    return GST_EVENT_TYPE(event) == GST_EVENT_CUSTOM_DOWNSTREAM &&
           gst_structure_has_name(gst_event_get_structure(const_cast<GstEvent *>(event)), name);
}
} // namespace opk::result_invalidation_event
