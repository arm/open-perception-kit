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

#include "ValidatorInternal.h"

#include <format>
#include <stdexcept>
#include <utility>
#include <variant>

namespace opk::config {
namespace {

template <typename T>
tl::expected<T, ValidationReport>
validateTypedJson(std::string_view json, std::string_view source, detail::DescriptorType type) {
    const auto &schemas = detail::embeddedSchemas();
    if (!schemas.has_value())
        return tl::unexpected{schemas.error()};

    auto result = detail::validateDocument(json, source, *schemas, type);
    if (!result.has_value())
        return tl::unexpected{std::move(result.error())};
    return std::get<T>(std::move(*result));
}

bool hasValidQualifiedId(const op::OpChainDescriptor::Op &op,
                         const detail::CompiledSchema &schema) {
    try {
        const auto id = op.qualifiedId();
        // A NUL terminates the regex input in jsoncons before the actual end of the ID.
        return id.find('\0') == std::string::npos && schema.is_valid(detail::Json(id));
    } catch (const std::invalid_argument &) {
        // A malformed factory key or invalid role has no qualified spelling.
        return false;
    }
}

} // namespace

tl::expected<nlohmann::json, ValidationReport> validatePipelineJson(std::string_view json,
                                                                    std::string_view source) {
    return validateTypedJson<nlohmann::json>(json, source, detail::DescriptorType::Pipeline);
}

tl::expected<opk::ModelDescriptor, ValidationReport> validateModelJson(std::string_view json,
                                                                       std::string_view source) {
    return validateTypedJson<opk::ModelDescriptor>(json, source, detail::DescriptorType::Model);
}

tl::expected<opk::op::OpChainDescriptor, ValidationReport>
validateOpChainJson(std::string_view json, std::string_view source) {
    return validateTypedJson<opk::op::OpChainDescriptor>(
        json, source, detail::DescriptorType::OpChain);
}

tl::expected<std::string, ValidationReport> supportedPipelineVersion() {
    const auto &schemas = detail::embeddedSchemas();
    if (!schemas.has_value())
        return tl::unexpected{schemas.error()};
    return schemas->pipelineVersion;
}

tl::expected<std::string, ValidationReport> supportedModelVersion() {
    const auto &schemas = detail::embeddedSchemas();
    if (!schemas.has_value())
        return tl::unexpected{schemas.error()};
    return schemas->modelVersion;
}

tl::expected<std::string, ValidationReport> supportedOpChainVersion() {
    const auto &schemas = detail::embeddedSchemas();
    if (!schemas.has_value())
        return tl::unexpected{schemas.error()};
    return schemas->opchainVersion;
}

ValidationReport validateOpChainSemantics(const opk::op::OpChainDescriptor &descriptor,
                                          std::string_view source) {
    const auto &schemas = detail::embeddedSchemas();
    if (!schemas) {
        return schemas.error();
    }

    auto report = detail::validateOpChainV3(descriptor, source);
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        if (hasValidQualifiedId(descriptor.ops[index], schemas->opId)) {
            continue;
        }
        report.issues.push_back(
            detail::makeIssue("opchain.v3.qualified-id",
                              ValidationPhase::Descriptor,
                              source,
                              std::format("/ops/{}/id", index),
                              "factory key and role must form a supported qualified ID"));
    }
    report.sort();
    return report;
}

} // namespace opk::config
