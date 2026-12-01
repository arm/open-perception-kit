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

#include <gst/gst.h>
#include <nlohmann/json_fwd.hpp>

namespace detection_filter_editor {
inline constexpr auto listCommand = "list_detection_filters";
inline constexpr auto describeCommand = "describe_filter_parameters";
inline constexpr auto setDetectionFilterCommand = "set_detection_filter";
/// Lists pipeline elements with eligible filter members, including instance IDs, paths and eligible
/// member IDs.
nlohmann::json inputFilterTargets(GstElement *pipeline);
/// Lists the available Python scripts and the directory from which they can be loaded.
nlohmann::json scriptChoices();
/// Returns the parameter descriptions for the installed script named in the request.
nlohmann::json describeParameters(const nlohmann::json &request);
/// Sets the script and parameters on the requested element instance and member, or throws on
/// failure.
nlohmann::json setDetectionFilter(GstElement *pipeline, const nlohmann::json &request);
} // namespace detection_filter_editor
