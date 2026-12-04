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
#pragma once

#include <cstddef>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "opk/AttributeMap.h"
#include "opk/Result.h"

#include "op/ExecutionMode.h"
#include "opk/JsonSchemas.h"

#include <nlohmann/json.hpp>

namespace opk::op {

enum class StageRole {
    Controller,
    Inference,
    ImagePreprocess,
    AudioPreprocess,
    InputPreprocess,
    Postprocess,
    IntermediateProcess
};

inline std::string makeDefaultInstanceId(std::string_view opId, std::size_t occurrence) {
    const auto isAsciiAlphaNumeric = [](char character) {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
               (character >= '0' && character <= '9');
    };
    std::string result(opId);
    for (char &character : result) {
        if (!isAsciiAlphaNumeric(character) && character != '.' && character != '_' &&
            character != '-')
            character = '-';
    }
    if (result.empty() || !isAsciiAlphaNumeric(result.front()))
        result.insert(0, "op-");
    return std::format("{}-{}", result, occurrence);
}

/**
 * @brief Descriptor for a chain of operations loaded from JSON.
 *
 * OpChainDescriptor defines the structure and configuration of an operation chain.
 * It is typically loaded from a JSON file and used to construct an OpChain at runtime.
 * Each operation in the descriptor specifies its library, name, optional loop ID,
 * and configuration attributes.
 */
struct OpChainDescriptor {

    /**
     * @brief Descriptor for a single operation in the chain.
     */
    struct Op {
        std::string id; ///< Factory key library/operation, independent of the selected role.
        std::string qualifiedId() const;
        void setQualifiedId(std::string_view qualified);
        std::optional<std::size_t>
            loopId; ///< Optional loop group ID; operations with equal IDs form a loop.
        AttributeMap
            attributes; ///< Configuration attributes passed to the operation's configure() method.
        std::string instanceId{}; ///< Optional stable identity for this operation instance.
        StageRole role{StageRole::IntermediateProcess}; ///< Selected use, verified against runtime
                                                        ///< capabilities.
    };

    std::string name;        ///< Internal name of the operation chain.
    std::string description; ///< Human-readable description of the operation chain.
    std::string displayName; ///< Optional user-facing model name.
    std::string task;        ///< Optional user-facing task description.
    std::string runtime;     ///< Optional user-facing inference runtime.

    std::vector<Op> ops; ///< List of operations in the chain, in execution order.
    std::string version; ///< Preserved on serialization.
    std::optional<ExecutionDefaults> execution{}; ///< Preprocessing defaults to CPU.

    std::filesystem::path directory{}; ///< File-backed origin for Op-owned resources.

    /**
     * @brief Parses an OpChainDescriptor from a JSON string.
     *
     * @param jsonString JSON string containing a descriptor object with "name" and "ops" fields.
     * @param source Descriptor source path used for diagnostics and filename routing.
     * @return OpChainDescriptor on success, or an error Result.
     */
    static opk::Result<OpChainDescriptor> fromJson(const std::string &jsonString,
                                                   const std::string &source = "opchain.json");
    /**
     * @brief Loads an OpChainDescriptor from a JSON file.
     *
     * @param path File path to the JSON descriptor file.
     * @return OpChainDescriptor with relative modelDescriptor attributes on all Ops and recognition
     * dictionaryFile paths joined to the OpChain directory without lexical normalization,
     * or an error Result. Absolute values are preserved.
     */
    static opk::Result<OpChainDescriptor> fromFile(const std::string &path);
};

} // namespace opk::op

// ---

#include <nlohmann/json.hpp>

namespace opk::op {

inline void to_json(nlohmann::json &j, const ExecutionMode mode) {
    j = toString(mode);
}

inline void from_json(const nlohmann::json &j, ExecutionMode &mode) {
    const auto value{j.get<std::string>()};
    if (value == "cpu")
        mode = ExecutionMode::Cpu;
    else if (value == "gpu")
        mode = ExecutionMode::Gpu;
    else
        throw std::invalid_argument("Execution must be cpu or gpu");
}

inline void to_json(nlohmann::json &j, const ExecutionDefaults &execution) {
    j = nlohmann::json::object();
    if (execution.preprocessing)
        j["preprocessing"] = *execution.preprocessing;
}

inline void from_json(const nlohmann::json &j, ExecutionDefaults &execution) {
    execution = {};
    if (j.contains("preprocessing"))
        execution.preprocessing = j.at("preprocessing").get<ExecutionMode>();
}

// ---- Op ----

inline void to_json(nlohmann::json &j, const OpChainDescriptor::Op &op) {
    j = nlohmann::json{{"id", op.qualifiedId()}, {"attributes", op.attributes}};
    if (!op.instanceId.empty())
        j["instanceId"] = op.instanceId;
    if (op.loopId.has_value())
        j["loopId"] = *op.loopId;
}

inline void from_json(const nlohmann::json &j, OpChainDescriptor::Op &op) {
    op.setQualifiedId(j.at("id").get_ref<const std::string &>());
    if (j.contains("instanceId"))
        j.at("instanceId").get_to(op.instanceId);
    else
        op.instanceId.clear();
    if (j.contains("loopId"))
        op.loopId = j.at("loopId").get<std::size_t>();
    else
        op.loopId.reset();
    if (j.contains("attributes"))
        j.at("attributes").get_to(op.attributes);
    else
        op.attributes.clear();
}

// ---- OpChainDescriptor ----

inline void to_json(nlohmann::json &j, const OpChainDescriptor &desc) {
    j = nlohmann::json{{"version", desc.version},
                       {"name", desc.name},
                       {"description", desc.description},
                       {"ops", desc.ops}};
    if (!desc.displayName.empty())
        j["displayName"] = desc.displayName;
    if (!desc.task.empty())
        j["task"] = desc.task;
    if (!desc.runtime.empty())
        j["runtime"] = desc.runtime;
    if (desc.execution)
        j["execution"] = *desc.execution;
}

inline void from_json(const nlohmann::json &j, OpChainDescriptor &desc) {
    desc.directory.clear();
    j.at("version").get_to(desc.version);
    j.at("name").get_to(desc.name);
    j.at("description").get_to(desc.description);
    j.at("ops").get_to(desc.ops);
    if (j.contains("displayName"))
        j.at("displayName").get_to(desc.displayName);
    if (j.contains("task"))
        j.at("task").get_to(desc.task);
    if (j.contains("runtime"))
        j.at("runtime").get_to(desc.runtime);
    if (j.contains("execution"))
        desc.execution = j.at("execution").get<ExecutionDefaults>();
    else
        desc.execution.reset();
}

} // namespace opk::op
