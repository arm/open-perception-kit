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
#include <array>
#include <span>
#include <vector>

namespace opk::stdop::preproc {

/// Batch-one arrival-order speaker cache (AOSC) and recent-frame FIFO.
/// Counts use 80 ms encoder frames, not 10 ms frontend frames. Not thread-safe.
class NemotronSpeakerCache {
  public:
    static constexpr size_t embeddingSize = 512;
    static constexpr size_t speakerCount = 8;

    struct Config {
        size_t fifoLength;
        size_t updatePeriod;
        size_t maxChunkFrames;
        size_t speakerCacheLength = 264;
        float predictionThreshold = 0.25f;
        float latestFramesBoost = 0.05f;
        float strongBoostRate = 0.75f;
        float weakBoostRate = 1.5f;
        float minPositiveRate = 0.5f;
    };

    /// Allocate bounded state/workspace and copy the model's 512-value silence embedding.
    /// Supports the export's one silence frame per speaker. Failure disables updates.
    opk::Result<void> configure(const Config &config, const std::span<const float> silenceEmbedding);
    /// Discard all embeddings and compression history, retaining allocated storage.
    void reset();

    size_t speakerFrames() const;
    size_t fifoFrames() const;
    size_t cachedFrames() const;
    bool isCompressed() const;

    /// Write [speaker cache, FIFO] directly into backend input [1, cachedFrames(), 512].
    /// Destination must fit; excess is untouched. A fresh/reset cache is truly empty.
    opk::Result<void> copyTo(const std::span<float> destination) const;

    /// chunkEmbeddings contains ONLY ceil(valid frontend frames / 8) new embedding rows.
    /// pooledProbabilities is the complete frame_probs output: old cache then new input
    /// (lookahead is allowed at the end and ignored). All rows are contiguous Float32.
    /// Finite embeddings and probabilities in [0,1] are caller preconditions; no value scan.
    /// Inputs/destination must not alias internal state. Shape/capacity errors leave state unchanged.
    opk::Result<void> update(const std::span<const float> chunkEmbeddings,
                             const std::span<const float> pooledProbabilities);

  private:
    void compress();
    void scoreFrames(const size_t frames);
    void boostSpeaker(const size_t speaker, const size_t frames, const size_t count, const float boost);

    Config config_{};
    bool configured_ = false;
    bool compressed_ = false;
    size_t minPositive_ = 0;
    size_t strongCount_ = 0;
    size_t weakCount_ = 0;
    std::array<float, embeddingSize> silence_{};
    std::vector<float> embeddings_;
    std::vector<float> probabilities_;
    std::vector<float> fifo_;
    std::vector<float> selectedEmbeddings_;
    std::vector<float> selectedProbabilities_;
    std::vector<float> scores_;
    std::vector<size_t> order_;
};

} // namespace opk::stdop::preproc
