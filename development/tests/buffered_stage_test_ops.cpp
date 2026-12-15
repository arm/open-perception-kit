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

#include "buffered_stage_test_ops.h"
#include <string_view>
extern "C" void *opk_create_op_instance(const char *name) {
    if (std::string_view(name) == "Pass") return static_cast<opk::op::Op *>(new buffered_test::Pass);
    if (std::string_view(name) == "Buffer") return static_cast<opk::op::Op *>(new buffered_test::Buffer);
    if (std::string_view(name) == "Sink") return static_cast<opk::op::Op *>(new buffered_test::Sink);
    return nullptr;
}
extern "C" void opk_delete_op_instance(void *instance) { delete static_cast<opk::op::Op *>(instance); }
