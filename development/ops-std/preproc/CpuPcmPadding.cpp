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

#include "CpuPcmPadding.h"

#include <algorithm>

namespace opk::stdop::preproc {

opk::Result<void> CpuPcmPadding::process(const std::span<float> destination) const {
    // Subtract only after checking the left count, avoiding overflow in their sum.
    if (leftSamples_ > destination.size() ||
        rightSamples_ > destination.size() - leftSamples_) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "PCM padding exceeds destination size"));
    }

    const auto left = destination.first(leftSamples_);
    const auto right = destination.last(rightSamples_);
    std::fill(left.begin(), left.end(), 0.0f);
    std::fill(right.begin(), right.end(), 0.0f);
    return {};
}

} // namespace opk::stdop::preproc
