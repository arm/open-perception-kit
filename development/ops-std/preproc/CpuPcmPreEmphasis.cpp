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

#include "CpuPcmPreEmphasis.h"

#include <cmath>

namespace opk::stdop::preproc {

opk::Result<void> CpuPcmPreEmphasis::process(const opk::PcmRingBuffer::View &pcm,
                                           const std::span<float> destination,
                                           const std::optional<float> precedingSample) const {
    return process(pcm, destination, {}, precedingSample);
}

opk::Result<void> CpuPcmPreEmphasis::process(const opk::PcmRingBuffer::View &pcm,
                                           const std::span<float> firstDestination,
                                           const std::span<float> secondDestination,
                                           const std::optional<float> precedingSample) const {
    if (firstDestination.size() > pcm.size() ||
        secondDestination.size() != pcm.size() - firstDestination.size() ||
        (!firstDestination.empty() && !firstDestination.data()) ||
        (!secondDestination.empty() && !secondDestination.data())) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Pre-emphasis requires one output Float32 per PCM sample"));
    }
    if (!std::isfinite(coefficient_) ||
        (precedingSample && !std::isfinite(*precedingSample))) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Pre-emphasis requires finite coefficient and predecessor"));
    }

    auto previous = precedingSample;
    size_t index = 0;
    for (const auto segment : {pcm.first(), pcm.second()}) {
        for (const float sample : segment) {
            const float filtered = previous ? sample - coefficient_ * *previous : sample;
            if (index < firstDestination.size())
                firstDestination[index] = filtered;
            else
                secondDestination[index - firstDestination.size()] = filtered;
            ++index;
            previous = sample;
        }
    }

    return {};
}

} // namespace opk::stdop::preproc
