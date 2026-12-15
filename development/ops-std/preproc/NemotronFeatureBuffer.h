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

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace opk::stdop::preproc {

/// Retains time-major LogMel frames for diar_step chunks and their lookahead.
/// Not thread-safe. Only real features are retained; padding exists only in the output.
class NemotronFeatureBuffer {
  public:
    static constexpr size_t featuresPerFrame = 128;
    static constexpr size_t frameMultiple = 8;

    struct Config {
        size_t chunkFrames;
        size_t rightContextFrames;
        size_t capacityFrames;
    };

    struct Window {
        uint64_t startFrame;       ///< Relative to the most recent reset().
        size_t validFrameCount;    ///< Current chunk, excluding lookahead and padding.
        size_t lookaheadFrameCount;
        size_t paddedFrameCount;   ///< Required model input shape is [1, this count, 128].
    };

    /// Chunk must be positive; chunk and right context must be multiples of eight.
    /// Capacity must hold their sum. Allocate once; failed configuration disables the buffer.
    opk::Result<void> configure(const Config &config);

    /// Append new contiguous, unpadded frontend frames. Input must contain whole 128-float frames.
    /// No finiteness scan. Drain windows or split deliveries when capacity is insufficient.
    /// Failure leaves buffered frames unchanged. Appending after finish() requires reset().
    opk::Result<void> append(const std::span<const float> features);

    void finish();

    /// Discards frames, stream position and EOS; keeps allocated storage.
    void reset();

    size_t availableInputFrames() const;

    /// Before EOS, waits for chunk plus full lookahead. At EOS, any remaining frame is ready.
    /// Use this metadata to resize the inference input before prepare().
    std::optional<Window> nextWindow() const;

    /// Copies one ready window into caller storage and advances only by validFrameCount.
    /// Lookahead is retained for subsequent windows. Destination must fit the padded window;
    /// excess capacity is untouched. No allocation; errors leave state and destination unchanged.
    opk::Result<Window> prepare(const std::span<float> destination);

  private:
    Config config_{};
    std::vector<float> storage_;
    size_t head_ = 0;
    size_t bufferedFrames_ = 0;
    uint64_t nextFrame_ = 0;
    bool finished_ = false;
};

} // namespace opk::stdop::preproc
