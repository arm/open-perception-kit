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

#include "CpuPcmPreEmphasis.h"
#include "opk/PcmRingBuffer.h"
#include "opk/Result.h"

#include <memory>
#include <optional>
#include <span>

namespace opk::stdop::preproc {

/// Streaming PCM preparation for diar_frontend.onnx; does not execute inference.
/// Stores only real pre-emphasized audio. Padding is written into the output tensor.
/// Not thread-safe. Call reset() at stream discontinuities.
class NemotronAudioStep {
  public:
    static constexpr size_t frameHopSamples = 160;
    static constexpr size_t contextSamples = 256;

    struct Config {
        size_t chunkSamples = 16000;
        size_t capacitySamples = 32000;
    };

    struct PreparedWindow {
        uint64_t startSample;
        size_t validSampleCount;
        size_t validFrameCount;
    };

    /// Allocates retained storage. Chunk size must be a positive multiple of 160;
    /// capacity must hold chunkSamples + 512 samples. A failed configuration disables the step.
    opk::Result<void> configure(const Config &config);

    /// Accepts only new contiguous mono Float32 16 kHz PCM. First input establishes
    /// the source position origin. The caller must supply finite PCM; samples are
    /// not scanned for finiteness here. Rejects gaps, overlap, and input exceeding
    /// availableInputSamples() without advancing stream state.
    opk::Result<void> append(const opk::PcmRingBuffer::View &newPcm);

    /// Signals EOS; subsequent appends fail until reset(). Repeated finish() is harmless.
    void finish();
    /// Discards audio, filter history, source position and EOS state; keeps allocation.
    void reset();

    /// Amount that may be appended without overwriting audio needed by the next window.
    /// Drain ready windows and/or split incoming audio when there is insufficient room.
    size_t availableInputSamples() const;
    bool hasReadyWindow() const;
    size_t getInputSampleCount() const;

    /// Copies one ready region to the caller's tensor and fills its boundary zeros.
    /// Destination must contain getInputSampleCount() floats. Success advances the
    /// emitted position; failure leaves the destination and emitted position unchanged.
    /// EOS emits only floor(remaining samples / 160) frames. No allocation occurs here.
    opk::Result<PreparedWindow> prepare(const std::span<float> destination);

  private:
    Config config_;

    std::unique_ptr<opk::PcmRingBuffer> pcm_;

    const CpuPcmPreEmphasis preEmphasis_{0.97f};

    std::optional<float> previousSample_;
    std::optional<uint64_t> sourceOrigin_;

    uint64_t nextSample_ = 0;

    bool finished_ = false;
};

} // namespace opk::stdop::preproc
