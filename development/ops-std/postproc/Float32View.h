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

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace opk::stdop::postproc {

// Borrows validated Float32 tensor storage, which may be unaligned.
struct Float32View {
    const std::uint8_t *data;

    float operator[](std::size_t index) const {
        float value;
        std::memcpy(&value, data + index * sizeof(float), sizeof(value));
        return value;
    }
};

} // namespace opk::stdop::postproc
