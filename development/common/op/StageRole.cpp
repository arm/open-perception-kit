/*
 * SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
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

#include "op/OpChainDescriptor.h"

#include <array>
#include <stdexcept>
#include <utility>

using opk::op::StageRole;

namespace {
constexpr auto StageRoles = std::to_array<std::pair<StageRole, std::string_view>>({
    {StageRole::Controller, "controller"},
    {StageRole::Inference, "inference"},
    {StageRole::ImagePreprocess, "image-preprocess"},
    {StageRole::AudioPreprocess, "audio-preprocess"},
    {StageRole::InputPreprocess, "input-preprocess"},
    {StageRole::Postprocess, "postprocess"},
    {StageRole::IntermediateProcess, "intermediate-process"},
});

std::string_view roleName(const StageRole role) {
    for (const auto &[candidate, name] : StageRoles) {
        if (role == candidate) {
            return name;
        }
    }
    throw std::invalid_argument("Unknown stage role");
}

StageRole parseRole(const std::string_view name) {
    for (const auto &[candidate, value] : StageRoles) {
        if (name == value) {
            return candidate;
        }
    }
    throw std::invalid_argument("Unknown stage role: " + std::string(name));
}

} // namespace

std::string opk::op::OpChainDescriptor::Op::qualifiedId() const {
    const auto separator = id.find('/');
    if (separator == std::string::npos) {
        throw std::invalid_argument("Invalid library/operation factory key: " + id);
    }
    return std::format(
        "{}/{}/{}", id.substr(0, separator), roleName(role), id.substr(separator + 1));
}

void opk::op::OpChainDescriptor::Op::setQualifiedId(const std::string_view qualified) {
    const auto first = qualified.find('/');
    const auto last = qualified.rfind('/');
    if (first == 0 || first == last || last + 1 == qualified.size() ||
        qualified.find('/', first + 1) != last) {
        throw std::invalid_argument("Expected library/role/operation: " + std::string(qualified));
    }
    const auto selectedRole = qualified.substr(first + 1, last - first - 1);
    role = parseRole(selectedRole);
    id = std::format("{}/{}", qualified.substr(0, first), qualified.substr(last + 1));
}
