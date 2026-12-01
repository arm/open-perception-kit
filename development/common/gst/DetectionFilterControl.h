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
inline constexpr char setDetectionFilterSignalName[] = "set-detection-filter";
inline constexpr char listMembersSupportingDetectionFilterSignalName[] =
    "list-members-supporting-detection-filter";

/**
 * The opkinfer and opktracker class initializers call this once to register two action signals
 * on their respective GStreamer element types. When a signal is emitted on an element instance,
 * its callback receives that instance.
 * @param objectClass OPK element class on which to register the signals.
 * @param setDetectionFilter Callback for `set-detection-filter`. Receives the element instance,
 * member ID, script path and JSON parameters. Returns nullptr on success or a newly allocated error
 * string.
 * @param listMembersSupportingDetectionFilter Callback returning a null-terminated array of
 * eligible member IDs.
 */
void registerDetectionFilterRelatedCallbacks(GObjectClass *objectClass,
                                             GCallback setDetectionFilter,
                                             GCallback listMembersSupportingDetectionFilter);

/**
 * Load a replacement filter before taking the element lock, then publish it for subsequent frames.
 * @param receiver Element instance whose object lock protects the filter update.
 * @param active Receiver's current snapshot of filters by member. On success this reference is
 *        updated. A frame already using the previous snapshot continues with that snapshot.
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
                          FiltersSnapshot &active,
                          const gchar *memberId,
                          const gchar *filterScript,
                          const gchar *parameters,
                          const std::function<bool()> &isCurrent = {});
} // namespace opk
