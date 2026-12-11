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

/// Fills the edges of an already allocated PCM tensor with zeros.
class CpuPcmPadding {
  public:
    CpuPcmPadding(const size_t leftSamples, const size_t rightSamples)
        : leftSamples_(leftSamples), rightSamples_(rightSamples) {}

    /// Destination includes both padding regions and the prepared PCM in between.
    /// Only the padding regions are written; the middle remains unchanged.
    /// Returns an error without writing if the padding does not fit.
    /// An empty middle is allowed; empty destination succeeds with zero padding.
    opk::Result<void> process(const std::span<float> destination) const;

  private:
    const size_t leftSamples_;
    const size_t rightSamples_;
};

} // namespace opk::stdop::preproc
