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

#include "preproc/NemotronFeatureBuffer.h"

#include <algorithm>
#include <limits>
#include <numeric>
#include <vector>
#include <gtest/gtest.h>

namespace {
using opk::stdop::preproc::NemotronFeatureBuffer;
constexpr size_t width = NemotronFeatureBuffer::featuresPerFrame;

std::vector<float> makeFeatures(const size_t frames) {
    std::vector<float> values(frames * width);
    std::iota(values.begin(), values.end(), 1.0f);
    return values;
}

TEST(NemotronFeatureBuffer, MatchesOfflineSlicingAcrossDeliverySizesAndRingWraps) {
    const auto source = makeFeatures(137);
    for (const size_t deliveryFrames : {1, 7, 100}) {
        SCOPED_TRACE(deliveryFrames);
        NemotronFeatureBuffer buffer;
        ASSERT_TRUE(buffer.configure({16, 8, 40}));
        size_t emitted = 0;
        std::vector<float> output(24 * width + 1, -1.0f);
        const auto drain = [&]() {
            while (const auto window = buffer.nextWindow()) {
                const size_t valid = std::min(size_t{16}, 137 - emitted);
                const size_t real = std::min(size_t{24}, 137 - emitted);
                const size_t padded = (real + 7) / 8 * 8;
                EXPECT_EQ(window->startFrame, emitted);
                EXPECT_EQ(window->validFrameCount, valid);
                EXPECT_EQ(window->lookaheadFrameCount, real - valid);
                EXPECT_EQ(window->paddedFrameCount, padded);
                output.assign(output.size(), -1.0f);
                const auto prepared = buffer.prepare(output);
                ASSERT_TRUE(prepared) << prepared.error().info;
                EXPECT_EQ(prepared->startFrame, window->startFrame);
                EXPECT_EQ(prepared->paddedFrameCount, window->paddedFrameCount);
                EXPECT_TRUE(std::equal(source.begin() + emitted * width,
                                       source.begin() + (emitted + real) * width, output.begin()));
                EXPECT_TRUE(std::all_of(output.begin() + real * width, output.begin() + padded * width,
                                        [](const float value) { return value == 0; }));
                EXPECT_EQ(output[padded * width], -1.0f);
                emitted += valid;
            }
        };
        size_t appended = 0;
        while (appended < 137) {
            const size_t count = std::min({deliveryFrames, buffer.availableInputFrames(), 137 - appended});
            ASSERT_GT(count, 0);
            ASSERT_TRUE(buffer.append(std::span(source).subspan(appended * width, count * width)));
            appended += count;
            drain();
        }
        buffer.finish();
        buffer.finish();
        EXPECT_EQ(buffer.availableInputFrames(), 0);
        drain();
        EXPECT_EQ(emitted, 137);
        EXPECT_FALSE(buffer.nextWindow());
        EXPECT_FALSE(buffer.append({}));
    }
}

TEST(NemotronFeatureBuffer, WaitsForLookaheadAndKeepsItForTheNextChunk) {
    NemotronFeatureBuffer buffer;
    ASSERT_TRUE(buffer.configure({8, 8, 24}));
    const auto source = makeFeatures(17);
    ASSERT_TRUE(buffer.append(std::span(source).first(8 * width)));
    EXPECT_FALSE(buffer.nextWindow());
    ASSERT_TRUE(buffer.append(std::span(source).subspan(8 * width, 8 * width)));
    ASSERT_TRUE(buffer.nextWindow());
    std::vector<float> output(16 * width);
    ASSERT_TRUE(buffer.prepare(output));
    EXPECT_EQ(buffer.availableInputFrames(), 16); // Eight lookahead frames remain.
    EXPECT_FALSE(buffer.nextWindow());
    ASSERT_TRUE(buffer.append(std::span(source).last(width)));
    buffer.finish();
    const auto window = buffer.prepare(output);
    ASSERT_TRUE(window);
    EXPECT_EQ(window->startFrame, 8);
    EXPECT_EQ(window->validFrameCount, 8);
    EXPECT_EQ(window->lookaheadFrameCount, 1);
    EXPECT_EQ(window->paddedFrameCount, 16);
    EXPECT_TRUE(std::equal(source.begin() + 8 * width, source.end(), output.begin()));
    const auto last = buffer.prepare(output);
    ASSERT_TRUE(last);
    EXPECT_EQ(last->startFrame, 16);
    EXPECT_EQ(last->validFrameCount, 1);
    EXPECT_EQ(last->lookaheadFrameCount, 0);
    EXPECT_EQ(last->paddedFrameCount, 8);
    EXPECT_TRUE(std::equal(source.end() - width, source.end(), output.begin()));
    EXPECT_FALSE(buffer.nextWindow());
}

TEST(NemotronFeatureBuffer, RejectsInvalidOperationsWithoutLosingBufferedFrames) {
    NemotronFeatureBuffer buffer;
    const auto source = makeFeatures(16);
    std::vector<float> output(16 * width, -1.0f);
    EXPECT_FALSE(buffer.append(source));
    EXPECT_FALSE(buffer.prepare(output));
    ASSERT_TRUE(buffer.configure({8, 8, 16}));
    ASSERT_TRUE(buffer.append({}));
    EXPECT_FALSE(buffer.append(std::span(source).first(width - 1)));
    EXPECT_EQ(buffer.availableInputFrames(), 16);
    ASSERT_TRUE(buffer.append(source));
    EXPECT_FALSE(buffer.append(source));
    EXPECT_FALSE(buffer.prepare(std::span(output).first(output.size() - 1)));
    EXPECT_TRUE(std::all_of(output.begin(), output.end(), [](const float value) { return value == -1; }));
    ASSERT_TRUE(buffer.nextWindow());
    EXPECT_EQ(buffer.nextWindow()->startFrame, 0);
    ASSERT_TRUE(buffer.prepare(output));
    EXPECT_EQ(source, output);
}

TEST(NemotronFeatureBuffer, ResetDiscardsPendingFramesAndRestartsPosition) {
    NemotronFeatureBuffer buffer;
    ASSERT_TRUE(buffer.configure({8, 0, 16}));
    const auto source = makeFeatures(8);
    ASSERT_TRUE(buffer.append(source));
    std::vector<float> output(8 * width);
    ASSERT_TRUE(buffer.prepare(output));
    ASSERT_TRUE(buffer.append(std::span(source).first(width)));
    buffer.finish();
    buffer.reset();
    EXPECT_FALSE(buffer.nextWindow());
    EXPECT_EQ(buffer.availableInputFrames(), 16);
    ASSERT_TRUE(buffer.append(source));
    const auto result = buffer.prepare(output);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->startFrame, 0);
    EXPECT_EQ(result->lookaheadFrameCount, 0);
    EXPECT_EQ(output, source);
    buffer.finish();
    EXPECT_FALSE(buffer.nextWindow());
}

TEST(NemotronFeatureBuffer, InvalidConfigurationDisablesTheBuffer) {
    NemotronFeatureBuffer buffer;
    for (const auto config : {NemotronFeatureBuffer::Config{0, 8, 16}, {7, 8, 16},
                              {8, 1, 16}, {8, 8, 15}, {8, 0, std::numeric_limits<size_t>::max()}}) {
        ASSERT_TRUE(buffer.configure({8, 8, 16}));
        EXPECT_FALSE(buffer.configure(config));
        EXPECT_FALSE(buffer.nextWindow());
        EXPECT_EQ(buffer.availableInputFrames(), 0);
        EXPECT_FALSE(buffer.append({}));
    }
}
} // namespace
