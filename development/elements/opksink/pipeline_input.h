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

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <tl/expected.hpp>
#include <vector>

namespace opk::pipeline_input {

inline constexpr size_t MaxRequestBytes = 8192;
inline constexpr size_t MaxControlMessageBytes = size_t{1024} * 1024;
inline constexpr size_t MaxRoiBytes = 4096;
inline constexpr int MaxNestingDepth = 32;
inline constexpr std::string_view Version = "1.0.0";

enum class Operation { Get, Set };

struct InputError {
    std::string code;
    std::string message;
};

struct SourceDimensions {
    uint32_t width;
    uint32_t height;
};

struct InputRequest {
    std::string requestId;
    uint64_t configurationId;
    std::vector<std::string> elementPath;
    Operation operation;
    // SET only. JSON null is the full-frame default, not an absent SET value.
    std::string valueJson;
    std::optional<SourceDimensions> expectedSource;
};

struct InputSnapshot {
    nlohmann::json value;
    std::optional<SourceDimensions> source;
    std::string producerId;
    std::string inferId;
};

// Envelope validation only. opkinfer owns ROI geometry and media validation.
// First parse for control dispatch, including legacy messages. Never dispatch from a lossy DOM.
tl::expected<nlohmann::json, InputError> parseControlMessage(const std::string_view text);
tl::expected<InputRequest, InputError> parseRequest(const std::string_view text);
nlohmann::json snapshotFields(const InputSnapshot &snapshot);
nlohmann::json makeResult(const InputRequest &request, const InputSnapshot &snapshot);
nlohmann::json makeRejection(const InputRequest &request, const InputError &error);
tl::expected<void, InputError> validateResult(const nlohmann::json &result);

} // namespace opk::pipeline_input
