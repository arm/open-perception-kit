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
#include <span>

#include "opk/Result.h"

namespace opk::stdop::preproc {

/// Copies time-major audio features and pads the frame count to a requested multiple.
class CpuAudioFeaturePadding {
  public:
    CpuAudioFeaturePadding(const size_t featuresPerFrame, const size_t frameMultiple)
        : featuresPerFrame_(featuresPerFrame), frameMultiple_(frameMultiple) {}

    /// Source contains nonempty, complete frames; both constructor parameters must be positive.
    /// Source and destination must not overlap. Samples are copied without finiteness checks.
    /// Returns the padded frame count, not the destination capacity. The caller must use that
    /// count for the inference input shape. Storage beyond the padded prefix is untouched.
    /// No allocations; invalid sizes return an error before writing to destination.
    opk::Result<size_t> process(const std::span<const float> source,
                               const std::span<float> destination) const;

    /// Same operation for a ring-buffer window split at a frame boundary.
    /// Each source span contains complete frames; either may be empty, but not both.
    opk::Result<size_t> process(const std::span<const float> first,
                               const std::span<const float> second,
                               const std::span<float> destination) const;

  private:
    const size_t featuresPerFrame_;
    const size_t frameMultiple_;
};

} // namespace opk::stdop::preproc
