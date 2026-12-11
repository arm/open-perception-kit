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

#include "Validator.h"
#include "opk/File.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <utility>

using namespace opk::op;

namespace {

std::filesystem::path resolvePathAgainstDirectory(std::filesystem::path reference,
                                                  const std::filesystem::path &directory) {
    return reference.is_absolute() ? std::move(reference) : directory / reference;
}

void resolvePathAttribute(opk::AttributeMap &attributes,
                          std::string_view attribute,
                          const std::filesystem::path &directory) {
    const std::string key(attribute);
    if (!attributes.contains(key))
        return;
    attributes.set(key, resolvePathAgainstDirectory(attributes.getString(key), directory).string());
}

void resolvePathArrayAttribute(OpChainDescriptor::Op &op,
                               std::string_view attribute,
                               const std::filesystem::path &directory) {
    const std::string key(attribute);
    if (!op.attributes.contains(key))
        return;

    opk::AttributeValue::Array resolved;
    for (const auto &value : op.attributes.getArray(key)) {
        resolved.emplace_back(resolvePathAgainstDirectory(value.asString(), directory).string());
    }
    op.attributes.setArray(key, std::move(resolved));
}

bool hasRelativePathAttribute(const OpChainDescriptor::Op &op, std::string_view attribute) {
    const std::string key(attribute);
    return op.attributes.contains(key) &&
           !std::filesystem::path(op.attributes.getString(key)).is_absolute();
}

bool hasRelativePathArrayAttribute(const OpChainDescriptor::Op &op, std::string_view attribute) {
    const std::string key(attribute);
    if (!op.attributes.contains(key))
        return false;

    return std::ranges::any_of(op.attributes.getArray(key), [](const auto &value) {
        return !std::filesystem::path(value.asString()).is_absolute();
    });
}

opk::Result<void> resolveDescriptorPaths(OpChainDescriptor &descriptor,
                                         const std::filesystem::path &source) {
    // Absolute resolved attributes remain idempotent when a plugin declares them as
    // files.
    std::error_code error;
    descriptor.directory = std::filesystem::absolute(source, error).parent_path();
    if (error) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, error.message()));
    }
    std::set<std::filesystem::path> modelDirectories;

    for (auto &op : descriptor.ops) {
        if (op.id == "opk-std-ops/GenericPostprocess" &&
            op.attributes.getStringOrDefault("parser", "") == "PaddleOcrRecognitionParser") {
            resolvePathAttribute(op.attributes, "dictionaryFile", descriptor.directory);
        }
        if (op.id == "opk-std-ops/InferenceController") {
            const auto filter = op.attributes.getObjectOrNull("filter");
            if (filter)
                resolvePathAttribute(*filter, "script", descriptor.directory);
        }
        resolvePathAttribute(op.attributes, "modelDescriptor", descriptor.directory);
        if (op.role != StageRole::Inference || !op.attributes.contains("modelDescriptor")) {
            continue;
        }
        modelDirectories.emplace(
            std::filesystem::path(op.attributes.getString("modelDescriptor")).parent_path());
    }

    for (auto &op : descriptor.ops) {
        if (op.id != "opk-python-ops/PythonScript")
            continue;

        if (const bool needsModelDirectory = hasRelativePathAttribute(op, "script") ||
                                             hasRelativePathArrayAttribute(op, "pythonPaths");
            !needsModelDirectory)
            continue;
        if (modelDirectories.empty()) {
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidData,
                          "relative PythonScript paths require an inference modelDescriptor"));
        }
        if (modelDirectories.size() != 1) {
            return tl::unexpected(OPK_ERROR(
                opk::ErrorFlag::InvalidData,
                "relative PythonScript paths are ambiguous with modelDescriptors in multiple "
                "directories; use absolute paths"));
        }

        const auto &modelDirectory = *modelDirectories.begin();
        resolvePathAttribute(op.attributes, "script", modelDirectory);
        resolvePathArrayAttribute(op, "pythonPaths", modelDirectory);
    }

    return {};
}

} // namespace

opk::Result<OpChainDescriptor> OpChainDescriptor::fromJson(const std::string &jsonString,
                                                           const std::string &source) {
    auto result = opk::config::validateOpChainJson(jsonString, source);
    if (!result.has_value())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, result.error().toText()));
    return std::move(*result);
}

opk::Result<OpChainDescriptor> OpChainDescriptor::fromFile(const std::string &path) {
    std::string content = opk::fs::loadTextOrDefault(path, "");
    auto descriptor = fromJson(content, path);
    if (descriptor.has_value()) {
        auto resolution = resolveDescriptorPaths(*descriptor, path);
        if (!resolution.has_value())
            return tl::unexpected(std::move(resolution.error()));
    }
    return descriptor;
}
