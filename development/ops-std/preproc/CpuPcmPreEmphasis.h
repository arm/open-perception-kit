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

#include <span>
#include <optional>

#include "opk/PcmRingBuffer.h"
#include "opk/Result.h"

namespace opk::stdop::preproc {

class CpuPcmPreEmphasis {
  public:
    explicit CpuPcmPreEmphasis(const float coefficient) : coefficient_(coefficient) {}

    /// The caller must ensure destination does not overlap either PCM view segment;
    /// overlap is not checked. Destination must contain one float per PCM sample.
    /// Without a predecessor, the first sample is unchanged.
    /// Empty input and output succeed when coefficient and optional predecessor are finite.
    opk::Result<void> process(const opk::PcmRingBuffer::View &pcm,
                              const std::span<float> destination,
                              const std::optional<float> precedingSample) const;

    /// Split-destination variant for writing directly into a ring reservation.
    /// The two output spans form one chronological destination and must not overlap
    /// each other or the PCM source. Their combined size must equal pcm.size().
    opk::Result<void> process(const opk::PcmRingBuffer::View &pcm,
                              const std::span<float> firstDestination,
                              const std::span<float> secondDestination,
                              const std::optional<float> precedingSample) const;

  private:
    const float coefficient_;
};

} // namespace opk::stdop::preproc
