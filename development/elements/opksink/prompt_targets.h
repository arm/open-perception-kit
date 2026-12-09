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

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <gst/gst.h>
#include <nlohmann/json.hpp>

struct PromptTarget {
    std::shared_ptr<GstElement> ingress;
    std::shared_ptr<GstElement> destination;
    std::string destinationName;
    std::string inferenceInstance;
    std::string sourceName;
    std::string inferId;
    guint64 generation = 0;
    std::string binding;
    nlohmann::json formats = nlohmann::json::array();
    bool routeSupported = false;
    std::string reason;
};

bool validPromptName(std::string_view value);

std::optional<std::map<std::string, PromptTarget>> discoverPromptTargets(GstElement *const sink);
