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
#include <set>

namespace opk::result_invalidation_event {
inline constexpr const char *name = "opk-results-invalidated";
inline void append(std::vector<OutputReference> &outputs, const OutputReference &output) {
    if (!output.producerId.empty() && std::ranges::find(outputs, output) == outputs.end())
        outputs.push_back(output);
}
inline std::string addressName(const OutputReference &output) {
    // Collision-free, GstStructure-safe names. Sticky-multi slots are keyed by
    // structure name, so independent addresses must never replace each other.
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result(name);
    for (const auto &field : {output.payloadType, output.producerId}) {
        result += '.';
        for (const unsigned char byte : field) {
            result += hex[byte >> 4];
            result += hex[byte & 15];
        }
    }
    return result;
}
inline GstEvent *create(const OutputReference &output) {
    auto *const structure = gst_structure_new_empty(addressName(output).c_str());
    result_requirement_event::writeList(structure, "outputs", std::vector{output});
    // GstPad retains serialized sticky events and replays them before buffers.
    // The buffer push preserves downstream GST_FLOW_FLUSHING vs permanent ERROR,
    // unlike the boolean event return across stock forwarding elements.
    return gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_STICKY, structure);
}
inline bool matches(const GstEvent *const event) {
    return GST_EVENT_TYPE(event) == GST_EVENT_CUSTOM_DOWNSTREAM_STICKY &&
           g_str_has_prefix(
               gst_structure_get_name(gst_event_get_structure(const_cast<GstEvent *>(event))),
               "opk-results-invalidated.");
}

inline bool publish(GstPad *const pad, const std::vector<OutputReference> &outputs) {
    // One retained slot per address, not per change. Bound dynamic producer churn
    // until pad deactivation; never evict an undelivered reset to fit the budget.
    constexpr size_t maxAddresses = 4096;
    std::set<std::string> names;
    for (guint index = 0;; ++index) {
        g_autoptr(GstEvent) event =
            gst_pad_get_sticky_event(pad, GST_EVENT_CUSTOM_DOWNSTREAM_STICKY, index);
        if (!event)
            break;
        if (matches(event))
            names.emplace(gst_structure_get_name(gst_event_get_structure(event)));
        if (names.size() > maxAddresses)
            return false;
    }
    for (const auto &output : outputs) {
        names.insert(addressName(output));
        if (names.size() > maxAddresses) {
            GST_ERROR_OBJECT(pad, "Invalidation address limit exceeded (4096); restart the stream");
            return false;
        }
    }
    for (const auto &output : outputs)
        if (!gst_pad_push_event(pad, create(output)))
            return false;
    return true;
}
} // namespace opk::result_invalidation_event
