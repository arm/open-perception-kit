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

#include "opk/DetectionFilter.h"
#include <gst/gst.h>

namespace opk {
// Element-owned ID of the current filter target, protected by the GstObject lock.
inline constexpr auto detectionFilterTargetIdKey = "opk-browser-filter-target-id";
inline constexpr auto setDetectionFilterSignalName = "set-detection-filter";
inline constexpr auto membersSupportingDetectionFilterProperty =
    "members-supporting-detection-filter";

/**
 * Register the read-only member list and the set-detection-filter action on an OPK element class.
 * @param objectClass Receiver class with its get_property callback already assigned.
 * @param membersPropertyId Receiver's property ID for the eligible member list.
 * @param setDetectionFilter Instance callback taking the member ID, script path and JSON settings.
 * Returns nullptr on success or a newly allocated error string.
 */
void registerDetectionFilterControls(GObjectClass *objectClass,
                                     guint membersPropertyId,
                                     GCallback setDetectionFilter);

/**
 * Load a replacement filter before taking the element lock, then publish it for subsequent frames.
 * @param receiver Element instance whose object lock protects the filter update.
 * @param runtimeFilterUpdates Receiver's current snapshot of filters by member. On success this
 * reference is updated. A frame already using the previous snapshot continues with that snapshot.
 * @param memberId Member ID already validated by the caller, such as an opkinfer controller
 * instance ID or the opktracker member `input`.
 * @param filterScript Path to the Python filter script. A null or empty path disables this member's
 * filter.
 * @param parameters JSON object containing keyword arguments for `filter_candidates`. A null
 *        pointer supplies an empty object. Disabling the filter ignores this argument.
 * @param isCurrent Optional check called with the receiver lock held just before replacing the
 *        snapshot. opkinfer uses it to reject an update if its OpChain changed during loading.
 * @return nullptr on success or an error string that the caller must free with g_free().
 */
gchar *setDetectionFilter(GstObject *receiver,
                          FiltersSnapshot &runtimeFilterUpdates,
                          const gchar *memberId,
                          const gchar *filterScript,
                          const gchar *parameters,
                          const std::function<bool()> &isCurrent = {});
} // namespace opk
