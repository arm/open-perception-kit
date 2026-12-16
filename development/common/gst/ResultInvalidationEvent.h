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
#include <bitset>
#include <charconv>
#include <map>
#include <stdexcept>

namespace opk::result_invalidation_event {
inline void append(std::vector<OutputReference> &outputs, const OutputReference &output) {
    if (!output.producerId.empty() && std::ranges::find(outputs, output) == outputs.end())
        outputs.push_back(output);
}
inline constexpr std::string_view slotPrefix = "opk-results-invalidated.slot.";
inline std::string slotName(const size_t slot) {
    return std::string(slotPrefix) + std::to_string(slot);
}
inline GstEvent *create(const OutputReference &output,
                        const size_t slot,
                        const std::vector<OutputReference> *const filterSources = nullptr) {
    if (slot >= MaxInvalidationAddresses)
        return nullptr;
    auto *const structure = gst_structure_new_empty(slotName(slot).c_str());
    result_requirement_event::writeList(structure, "outputs", std::vector{output});
    if (filterSources)
        result_requirement_event::writeList(structure, "filter-inputs", *filterSources);
    // GstPad retains serialized sticky events and replays them before buffers.
    // The buffer push preserves downstream GST_FLOW_FLUSHING vs permanent ERROR,
    // unlike the boolean event return across stock forwarding elements.
    return gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_STICKY, structure);
}
inline bool matches(const GstEvent *const event) {
    return GST_EVENT_TYPE(event) == GST_EVENT_CUSTOM_DOWNSTREAM_STICKY &&
           std::string_view(
               gst_structure_get_name(gst_event_get_structure(const_cast<GstEvent *>(event))))
               .starts_with(slotPrefix);
}

inline FilterSourceMap readFilterSources(const GstStructure *const structure) {
    const auto *const value = gst_structure_get_value(structure, "filter-inputs");
    if (!value)
        return {};
    if (!GST_VALUE_HOLDS_LIST(value) || gst_value_list_get_size(value) > MaxInvalidationAddresses)
        throw std::invalid_argument("Invalid filter-inputs in invalidation event");
    const auto outputs = result_requirement_event::readOutputs(structure, "outputs");
    const auto inputs = result_requirement_event::readOutputs(structure, "filter-inputs");
    if (outputs.size() != 1 || inputs.size() != gst_value_list_get_size(value))
        throw std::invalid_argument("Invalid filter-inputs in invalidation event");
    return {{outputs.front().producerId, inputs}};
}

inline bool publish(GstPad *const pad,
                    const std::vector<OutputReference> &outputs,
                    const FilterSourceMap &filterSources = {}) {
    // One retained slot per address, not per change. Bound dynamic producer churn
    // until pad deactivation; never evict an undelivered reset to fit the budget.
    using Key = std::pair<std::string, std::string>;
    const auto filteredType =
        outputCapability<open_perception_kit::metadata::FilteredDetectionsT>().payloadType;
    struct Slots {
        std::map<Key, size_t> addresses;
        std::bitset<MaxInvalidationAddresses> used;
        bool valid = true;
    } slots;
    // One traversal, regardless of the number of sticky entries. Slot names form
    // a bounded vocabulary: producer IDs stay in values, never interned names.
    gst_pad_sticky_events_foreach(
        pad,
        [](GstPad *, GstEvent **event, gpointer data) -> gboolean {
            auto &state = *static_cast<Slots *>(data);
            if (!matches(*event))
                return TRUE;
            const auto *const structure = gst_event_get_structure(*event);
            const std::string_view digits =
                std::string_view(gst_structure_get_name(structure)).substr(slotPrefix.size());
            size_t slot = 0;
            const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), slot);
            const auto addresses = result_requirement_event::readOutputs(structure, "outputs");
            if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() ||
                slot >= MaxInvalidationAddresses || digits != std::to_string(slot) ||
                state.used.test(slot) || addresses.size() != 1) {
                state.valid = false;
                return FALSE;
            }
            state.used.set(slot);
            state.valid = state.addresses
                              .emplace(Key{addresses[0].payloadType, addresses[0].producerId}, slot)
                              .second;
            return state.valid;
        },
        &slots);
    if (!slots.valid) {
        GST_ERROR_OBJECT(pad, "Invalid or colliding invalidation slots");
        return false;
    }
    size_t nextSlot = 0;
    for (const auto &output : outputs) {
        const auto sources = filterSources.find(output.producerId);
        if (output.payloadType == filteredType && sources != filterSources.end() &&
            sources->second.size() > MaxInvalidationAddresses) {
            GST_ERROR_OBJECT(pad, "Filter source limit exceeded");
            return false;
        }
        const Key key{output.payloadType, output.producerId};
        if (!slots.addresses.contains(key)) {
            while (nextSlot < MaxInvalidationAddresses && slots.used.test(nextSlot))
                ++nextSlot;
            if (nextSlot == MaxInvalidationAddresses || output.producerId.empty()) {
                GST_ERROR_OBJECT(
                    pad,
                    "Invalidation address limit exceeded or empty producer; restart the stream");
                return false;
            }
            slots.addresses.emplace(key, nextSlot);
            slots.used.set(nextSlot);
        }
    }
    for (const auto &output : outputs) {
        const auto sources = filterSources.find(output.producerId);
        const auto *const inputs =
            sources != filterSources.end() && output.payloadType == filteredType ? &sources->second
                                                                                 : nullptr;
        if (!gst_pad_push_event(pad,
                                create(output,
                                       slots.addresses.at({output.payloadType, output.producerId}),
                                       inputs)))
            return false;
    }
    return true;
}
} // namespace opk::result_invalidation_event
