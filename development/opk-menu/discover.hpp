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

#include "opk/Result.h"

#include <string>
#include <string_view>
#include <vector>

namespace opk::menu {

struct OpChainDependencies {
    std::vector<std::string> modelFiles;
    bool requiresExecuTorch{};
};

struct ExecuTorchDependencyStatus {
    std::string pluginPath;
    bool pluginFound;
};

[[nodiscard]] std::vector<std::string> discover_opchain_paths(std::string_view pipeline);

[[nodiscard]] opk::Result<OpChainDependencies>
discover_opchain_dependencies(const std::string &opchain_path);

[[nodiscard]] ExecuTorchDependencyStatus
check_executorch_dependency(const std::string &plugin_directory);

[[nodiscard]] bool is_remote_reference(std::string_view value);

[[nodiscard]] std::vector<std::string> discover_media_files(std::string_view pipeline);

} // namespace opk::menu
