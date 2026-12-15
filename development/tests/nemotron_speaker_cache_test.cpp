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

#include "preproc/NemotronSpeakerCache.h"
#include "nemotron_cache_fixture.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <limits>

namespace {
using opk::stdop::preproc::NemotronSpeakerCache;
using Cache = NemotronSpeakerCache;

std::vector<float> embeddings(const size_t first, const size_t frames) {
    std::vector<float> values(frames * Cache::embeddingSize);
    for (size_t frame = 0; frame < frames; ++frame)
        for (size_t k = 0; k < Cache::embeddingSize; ++k)
            values[frame * Cache::embeddingSize + k] = static_cast<float>(first + frame) + static_cast<float>(k) / 1024;
    return values;
}
std::array<float, Cache::embeddingSize> silence() {
    std::array<float, Cache::embeddingSize> values;
    for (size_t k = 0; k < values.size(); ++k)
        values[k] = -1 + static_cast<float>(k) / 1024;
    return values;
}
std::vector<float> probabilities(const size_t rows, const size_t step, const bool tied) {
    std::vector<float> values(rows * Cache::speakerCount);
    for (size_t row = 0; row < rows; ++row) {
        for (size_t speaker = 0; speaker < Cache::speakerCount; ++speaker) {
            size_t value = 3 + (row * 17 + speaker * 11 + step * 7) % 13;
            if (speaker == (row + step) % 8) value = 55 + (row * 7 + step * 3) % 40;
            if (row % 5 == 0 && speaker == (row + step + 1) % 8) value = 65;
            if (row % 7 == 0) value = 49;
            if (row % 11 == 0) value = 95;
            if (tied) value = speaker == row % 8 ? 90 : 1;
            values[row * Cache::speakerCount + speaker] = static_cast<float>(value) / 100;
        }
    }
    return values;
}
std::vector<float> cached(const Cache &cache) {
    std::vector<float> result(cache.cachedFrames() * Cache::embeddingSize);
    EXPECT_TRUE(cache.copyTo(result));
    return result;
}

TEST(NemotronSpeakerCache, MatchesNumpyOracleAcrossFifoAndRepeatedCompression) {
    for (const auto &scenario : cacheScenarios) {
        SCOPED_TRACE(testing::Message() << "FIFO=" << scenario.fifo << " tied=" << scenario.tied);
        Cache cache;
        const auto maximum = *std::max_element(scenario.chunks.begin(), scenario.chunks.end());
        ASSERT_TRUE(cache.configure({scenario.fifo, scenario.period, maximum, scenario.budget}, silence()));
        size_t identifier = 0;
        size_t snapshot = 0;
        for (size_t step = 0; step < scenario.chunks.size(); ++step) {
            SCOPED_TRACE(step);
            const size_t frames = scenario.chunks[step];
            const auto chunk = embeddings(identifier, frames);
            identifier += frames;
            const auto probs = probabilities(cache.cachedFrames() + frames + 2, step, scenario.tied);
            ASSERT_TRUE(cache.update(chunk, probs));
            EXPECT_LE(cache.fifoFrames(), scenario.fifo);
            EXPECT_LE(cache.speakerFrames(), scenario.budget);
            if (snapshot == scenario.snapshots.size() || scenario.snapshots[snapshot].step != step)
                continue;
            const auto &expected = scenario.snapshots[snapshot++];
            EXPECT_EQ(cache.speakerFrames(), expected.speakers);
            EXPECT_EQ(cache.fifoFrames(), expected.fifo);
            EXPECT_EQ(cache.isCompressed(), expected.compressed);
            const auto actual = cached(cache);
            ASSERT_EQ(actual.size(), expected.rows.size() * Cache::embeddingSize);
            for (size_t row = 0; row < expected.rows.size(); ++row) {
                for (size_t k = 0; k < Cache::embeddingSize; ++k) {
                    ASSERT_EQ(actual[row * Cache::embeddingSize + k],
                              static_cast<float>(expected.rows[row]) + static_cast<float>(k) / 1024)
                        << "row=" << row << " channel=" << k;
                }
            }
        }
        EXPECT_EQ(snapshot, scenario.snapshots.size());
    }
}

TEST(NemotronSpeakerCache, KeepsRecentFramesAndWritesSpeakerCacheBeforeFifo) {
    Cache cache;
    ASSERT_TRUE(cache.configure({3, 2, 4, 24}, silence()));
    EXPECT_TRUE(cache.copyTo({}));
    ASSERT_TRUE(cache.update(embeddings(0, 3), probabilities(5, 0, false)));
    EXPECT_EQ(cache.speakerFrames(), 0u);
    EXPECT_EQ(cache.fifoFrames(), 3u);
    ASSERT_TRUE(cache.update(embeddings(3, 1), probabilities(6, 1, false)));
    EXPECT_EQ(cache.speakerFrames(), 2u);
    EXPECT_EQ(cache.fifoFrames(), 2u);
    EXPECT_EQ(cached(cache), embeddings(0, 4));
    std::vector<float> destination(4 * Cache::embeddingSize + 10, 99);
    ASSERT_TRUE(cache.copyTo(destination));
    EXPECT_TRUE(std::all_of(destination.end() - 10, destination.end(), [](const float v) { return v == 99; }));
}

TEST(NemotronSpeakerCache, FillsUnselectedFramesWithTheModelSilenceEmbedding) {
    Cache cache;
    ASSERT_TRUE(cache.configure({0, 1, 32, 24}, silence()));
    ASSERT_TRUE(cache.update(embeddings(0, 32), std::vector<float>(32 * 8, 0)));
    EXPECT_TRUE(cache.isCompressed());
    EXPECT_EQ(cache.speakerFrames(), 24u);
    const auto actual = cached(cache);
    const auto expected = silence();
    for (size_t i = 0; i < actual.size(); ++i)
        EXPECT_EQ(actual[i], expected[i % Cache::embeddingSize]);
}

TEST(NemotronSpeakerCache, ResetRemovesCompressedStateAndAllowsIndependentReuse) {
    Cache cache;
    ASSERT_TRUE(cache.configure({0, 1, 32, 24}, silence()));
    ASSERT_TRUE(cache.update(embeddings(0, 32), probabilities(32, 0, true)));
    ASSERT_TRUE(cache.isCompressed());
    cache.reset();
    cache.reset();
    EXPECT_EQ(cache.cachedFrames(), 0u);
    EXPECT_FALSE(cache.isCompressed());
    EXPECT_TRUE(cache.copyTo({}));
    ASSERT_TRUE(cache.update(embeddings(100, 1), probabilities(1, 0, false)));
    EXPECT_EQ(cached(cache), embeddings(100, 1));
    EXPECT_FALSE(cache.isCompressed());
}

TEST(NemotronSpeakerCache, RejectsInvalidDimensionsWithoutChangingStateOrDestination) {
    Cache cache;
    EXPECT_FALSE(cache.update(embeddings(0, 1), probabilities(1, 0, false)));
    ASSERT_TRUE(cache.configure({3, 2, 4, 24}, silence()));
    ASSERT_TRUE(cache.update(embeddings(0, 3), probabilities(3, 0, false)));
    const auto before = cached(cache);
    EXPECT_FALSE(cache.update({}, {}));
    EXPECT_FALSE(cache.update(std::vector<float>(511), probabilities(4, 0, false)));
    EXPECT_FALSE(cache.update(embeddings(3, 5), probabilities(8, 0, false)));
    EXPECT_FALSE(cache.update(embeddings(3, 1), probabilities(3, 0, false)));
    EXPECT_FALSE(cache.update(embeddings(3, 1), std::vector<float>(33)));
    EXPECT_EQ(cached(cache), before);
    std::vector<float> small(3, 17);
    EXPECT_FALSE(cache.copyTo(small));
    EXPECT_EQ(small, std::vector<float>(3, 17));
}

TEST(NemotronSpeakerCache, InvalidConfigurationDisablesUpdates) {
    Cache cache;
    const auto sil = silence();
    const Cache::Config valid{3, 2, 4, 24};
    ASSERT_TRUE(cache.configure(valid, sil));
    EXPECT_FALSE(cache.configure(valid, std::span(sil).first(511)));
    EXPECT_FALSE(cache.update(embeddings(0, 1), probabilities(1, 0, false)));
    for (const size_t length : {0, 7, 25}) {
        auto config = valid;
        config.speakerCacheLength = length;
        EXPECT_FALSE(cache.configure(config, sil));
    }
    auto config = valid;
    config.updatePeriod = 0;
    EXPECT_FALSE(cache.configure(config, sil));
    config = valid;
    config.maxChunkFrames = std::numeric_limits<size_t>::max();
    EXPECT_FALSE(cache.configure(config, sil));
    config = valid;
    config.predictionThreshold = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(cache.configure(config, sil));
    config = valid;
    config.weakBoostRate = -1;
    EXPECT_FALSE(cache.configure(config, sil));
    ASSERT_TRUE(cache.configure(valid, sil));
    EXPECT_TRUE(cache.copyTo({}));
}
} // namespace
