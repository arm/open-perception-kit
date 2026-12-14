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

#include "CpuAudioFeaturePadding.h"

#include <algorithm>

namespace opk::stdop::preproc {

opk::Result<size_t> CpuAudioFeaturePadding::process(const std::span<const float> source,
                                                   const std::span<float> destination) const {
    if (featuresPerFrame_ == 0 || frameMultiple_ == 0 || source.empty() ||
        source.size() % featuresPerFrame_ != 0)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Feature padding requires complete frames and positive dimensions"));

    const size_t frames = source.size() / featuresPerFrame_;
    const size_t remainder = frames % frameMultiple_;
    const size_t paddingFrames = remainder == 0 ? 0 : frameMultiple_ - remainder;
    const size_t capacityFrames = destination.size() / featuresPerFrame_;

    // Check capacity before addition and multiplication, so oversized requests cannot wrap.
    if (frames > capacityFrames || paddingFrames > capacityFrames - frames)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Padded features exceed destination size"));

    const size_t paddedFrames = frames + paddingFrames;
    const auto output = destination.first(paddedFrames * featuresPerFrame_);
    std::copy(source.begin(), source.end(), output.begin());

    const auto padding = output.subspan(source.size());
    std::fill(padding.begin(), padding.end(), 0.0f);

    return paddedFrames;
}

} // namespace opk::stdop::preproc
