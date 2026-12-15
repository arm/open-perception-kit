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

#include "NemotronSpeakerCache.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace opk::stdop::preproc {

opk::Result<void> NemotronSpeakerCache::configure(const Config &config,
                                                  const std::span<const float> silenceEmbedding) {
    configured_ = false;
    reset();
    const size_t maxRows = embeddings_.max_size() / embeddingSize;
    if (silenceEmbedding.size() != embeddingSize || config.maxChunkFrames == 0 ||
        config.updatePeriod == 0 || config.speakerCacheLength < speakerCount ||
        config.speakerCacheLength % speakerCount != 0 ||
        config.speakerCacheLength >= maxRows || config.fifoLength >= maxRows - config.speakerCacheLength ||
        config.maxChunkFrames >= maxRows - config.speakerCacheLength - config.fifoLength ||
        !std::isfinite(config.predictionThreshold) || config.predictionThreshold <= 0 || config.predictionThreshold > 0.5f ||
        !std::isfinite(config.latestFramesBoost) || config.latestFramesBoost < 0 ||
        !std::isfinite(config.strongBoostRate) || config.strongBoostRate < 0 ||
        !std::isfinite(config.weakBoostRate) || config.weakBoostRate < 0 ||
        !std::isfinite(config.minPositiveRate) || config.minPositiveRate < 0 || config.minPositiveRate > 1)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid Nemotron speaker cache configuration"));

    const size_t workRows = config.speakerCacheLength + config.fifoLength + config.maxChunkFrames;
    try {
        embeddings_.reserve(workRows * embeddingSize);
        probabilities_.reserve(workRows * speakerCount);
        fifo_.reserve((config.fifoLength + config.maxChunkFrames) * embeddingSize);
        selectedEmbeddings_.reserve(workRows * embeddingSize);
        selectedProbabilities_.reserve(workRows * speakerCount);
        scores_.reserve((workRows + 1) * speakerCount);
        order_.reserve((workRows + 1) * speakerCount);
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, error.what()));
    }
    config_ = config;
    const size_t budget = config.speakerCacheLength / speakerCount - 1;
    const auto count = [budget, workRows](const float rate) {
        return static_cast<size_t>(std::min(std::floor(static_cast<double>(budget) * rate),
                                            static_cast<double>(workRows)));
    };
    minPositive_ = count(config.minPositiveRate);
    strongCount_ = count(config.strongBoostRate);
    weakCount_ = count(config.weakBoostRate);
    std::copy(silenceEmbedding.begin(), silenceEmbedding.end(), silence_.begin());
    configured_ = true;
    return {};
}

void NemotronSpeakerCache::reset() {
    embeddings_.clear();
    probabilities_.clear();
    fifo_.clear();
    compressed_ = false;
}

size_t NemotronSpeakerCache::speakerFrames() const { return embeddings_.size() / embeddingSize; }
size_t NemotronSpeakerCache::fifoFrames() const { return fifo_.size() / embeddingSize; }
size_t NemotronSpeakerCache::cachedFrames() const { return speakerFrames() + fifoFrames(); }
bool NemotronSpeakerCache::isCompressed() const { return compressed_; }

opk::Result<void> NemotronSpeakerCache::copyTo(const std::span<float> destination) const {
    if (!configured_ || destination.size() < embeddings_.size() + fifo_.size())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Destination must fit the configured speaker cache"));
    const auto end = std::copy(embeddings_.begin(), embeddings_.end(), destination.begin());
    std::copy(fifo_.begin(), fifo_.end(), end);
    return {};
}

opk::Result<void> NemotronSpeakerCache::update(const std::span<const float> chunkEmbeddings,
                                              const std::span<const float> pooledProbabilities) {
    const size_t chunk = chunkEmbeddings.size() / embeddingSize;
    if (!configured_ || chunk == 0 || chunk > config_.maxChunkFrames ||
        chunkEmbeddings.size() % embeddingSize != 0 || pooledProbabilities.size() % speakerCount != 0 ||
        pooledProbabilities.size() / speakerCount < cachedFrames() + chunk)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid Nemotron cache update dimensions"));

    const size_t oldSpeakerFrames = speakerFrames();
    fifo_.insert(fifo_.end(), chunkEmbeddings.begin(), chunkEmbeddings.end());
    const size_t frames = fifoFrames();
    if (frames <= config_.fifoLength)
        return {};
    const size_t popped = std::min(std::max(config_.updatePeriod, frames - config_.fifoLength), frames);

    // Before the first compression, the model may revise probabilities of stored frames.
    // Afterwards retain the selected scores, as in AOSC, rather than replacing their history.
    if (!compressed_)
        std::copy_n(pooledProbabilities.begin(), probabilities_.size(), probabilities_.begin());
    embeddings_.insert(embeddings_.end(), fifo_.begin(), fifo_.begin() + popped * embeddingSize);
    probabilities_.insert(probabilities_.end(), pooledProbabilities.begin() + oldSpeakerFrames * speakerCount,
                          pooledProbabilities.begin() + (oldSpeakerFrames + popped) * speakerCount);
    std::move(fifo_.begin() + popped * embeddingSize, fifo_.end(), fifo_.begin());
    fifo_.resize((frames - popped) * embeddingSize);
    if (speakerFrames() > config_.speakerCacheLength) {
        compress();
        compressed_ = true;
    }
    return {};
}

void NemotronSpeakerCache::scoreFrames(const size_t frames) {
    const float negativeInfinity = -std::numeric_limits<float>::infinity();
    scores_.resize((frames + 1) * speakerCount);
    std::array<size_t, speakerCount> positiveCounts{};
    const float logHalf = std::log(0.5f);
    for (size_t frame = 0; frame < frames; ++frame) {
        std::array<float, speakerCount> complements;
        float sum = 0;
        for (size_t speaker = 0; speaker < speakerCount; ++speaker) {
            complements[speaker] = std::log(std::max(1.0f - probabilities_[frame * speakerCount + speaker],
                                                     config_.predictionThreshold));
            sum += complements[speaker];
        }
        for (size_t speaker = 0; speaker < speakerCount; ++speaker) {
            const float p = probabilities_[frame * speakerCount + speaker];
            const float score = p > 0.5f ? std::log(std::max(p, config_.predictionThreshold)) -
                                              complements[speaker] + sum - logHalf : negativeInfinity;
            scores_[speaker * (frames + 1) + frame] = score;
            positiveCounts[speaker] += score > 0;
        }
    }
    for (size_t speaker = 0; speaker < speakerCount; ++speaker) {
        for (size_t frame = 0; frame < frames; ++frame) {
            auto &score = scores_[speaker * (frames + 1) + frame];
            if (score <= 0 && positiveCounts[speaker] >= minPositive_)
                score = negativeInfinity;
            if (frame >= config_.speakerCacheLength)
                score += config_.latestFramesBoost;
        }
        boostSpeaker(speaker, frames, strongCount_, -2.0f * logHalf);
        boostSpeaker(speaker, frames, weakCount_, -logHalf);
        // One silence candidate per speaker, always preferred to speech candidates.
        scores_[speaker * (frames + 1) + frames] = std::numeric_limits<float>::infinity();
    }
}

void NemotronSpeakerCache::boostSpeaker(const size_t speaker, const size_t frames,
                                         const size_t count, const float boost) {
    order_.resize(frames);
    std::iota(order_.begin(), order_.end(), size_t{0});
    const auto offset = speaker * (frames + 1);
    std::sort(order_.begin(), order_.end(), [this, offset](const size_t a, const size_t b) {
        const auto left = scores_[offset + a];
        const auto right = scores_[offset + b];
        return left != right ? left > right : a < b;
    });
    for (size_t i = 0; i < std::min(count, frames); ++i)
        scores_[offset + order_[i]] += boost;
}

void NemotronSpeakerCache::compress() {
    const size_t frames = speakerFrames();
    scoreFrames(frames);
    order_.resize(scores_.size());
    std::iota(order_.begin(), order_.end(), size_t{0});
    // Speaker-major ranking, with lowest frame index breaking ties deterministically.
    std::sort(order_.begin(), order_.end(), [this](const size_t a, const size_t b) {
        return scores_[a] != scores_[b] ? scores_[a] > scores_[b] : a < b;
    });
    order_.resize(config_.speakerCacheLength);
    for (auto &index : order_)
        if (scores_[index] == -std::numeric_limits<float>::infinity())
            index = scores_.size(); // Unfilled positions become silence, after selected frames.
    std::sort(order_.begin(), order_.end());
    selectedEmbeddings_.resize(config_.speakerCacheLength * embeddingSize);
    selectedProbabilities_.resize(config_.speakerCacheLength * speakerCount);
    for (size_t row = 0; row < order_.size(); ++row) {
        const size_t frame = order_[row] == scores_.size() ? frames : order_[row] % (frames + 1);
        const auto source = frame == frames ? silence_.data() : embeddings_.data() + frame * embeddingSize;
        std::copy_n(source, embeddingSize, selectedEmbeddings_.begin() + row * embeddingSize);
        auto probabilities = selectedProbabilities_.begin() + row * speakerCount;
        if (frame == frames)
            std::fill_n(probabilities, speakerCount, 0.0f);
        else
            std::copy_n(probabilities_.begin() + frame * speakerCount, speakerCount, probabilities);
    }
    embeddings_.swap(selectedEmbeddings_);
    probabilities_.swap(selectedProbabilities_);
}

} // namespace opk::stdop::preproc
