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

#include "gst/DetectionFilterControl.h"

namespace opk {
void registerDetectionFilterControls(GObjectClass *objectClass,
                                     guint membersPropertyId,
                                     GCallback setDetectionFilter) {
    g_object_class_install_property(
        objectClass,
        membersPropertyId,
        g_param_spec_boxed(membersSupportingDetectionFilterProperty,
                           "Filter targets",
                           "Members supporting a detection filter",
                           G_TYPE_STRV,
                           static_cast<GParamFlags>(G_PARAM_READABLE | G_PARAM_STATIC_STRINGS)));
    g_signal_new_class_handler(setDetectionFilterSignalName,
                               G_TYPE_FROM_CLASS(objectClass),
                               static_cast<GSignalFlags>(G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION),
                               setDetectionFilter,
                               nullptr,
                               nullptr,
                               nullptr,
                               G_TYPE_STRING,
                               3,
                               G_TYPE_STRING,
                               G_TYPE_STRING,
                               G_TYPE_STRING);
}

gchar *setDetectionFilter(GstObject *receiver,
                          FiltersSnapshot &runtimeFilterUpdates,
                          const gchar *memberId,
                          const gchar *filterScript,
                          const gchar *parameters,
                          const std::function<bool()> &isCurrent) {
    DetectionFilter replacementFilter;
    const bool scriptIsNotEmpty = filterScript && *filterScript;
    if (scriptIsNotEmpty) {
        auto loadedFilter = loadDetectionFilter(filterScript, parameters ? parameters : "{}");
        if (!loadedFilter)
            return g_strdup(loadedFilter.error().info.c_str());
        replacementFilter = std::move(*loadedFilter);
    }
    FiltersSnapshot previous;
    {
        g_autoptr(GMutexLocker) lock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(receiver));
        if (isCurrent && !isCurrent())
            return g_strdup("The target OpChain has changed; set the filter on the current chain");
        auto updated = runtimeFilterUpdates ? std::make_shared<MemberFilters>(*runtimeFilterUpdates)
                                            : std::make_shared<MemberFilters>();
        (*updated)[memberId] = std::move(replacementFilter);
        previous = std::exchange(runtimeFilterUpdates, std::move(updated));
    }
    return nullptr;
}
} // namespace opk
