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

#include "preproc/NemotronAudioStep.h"

#include <algorithm>
#include <array>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

namespace {
using opk::stdop::preproc::NemotronAudioStep;

TEST(NemotronAudioStep, ValidatesConfigurationAndDisablesFailedReconfiguration) {
    NemotronAudioStep step;
    EXPECT_FALSE(step.hasReadyWindow());
    EXPECT_EQ(step.availableInputSamples(), 0u);
    EXPECT_EQ(step.getInputSampleCount(), 0u);
    EXPECT_FALSE(step.configure({0, 1000}));
    EXPECT_FALSE(step.configure({159, 1000}));
    EXPECT_FALSE(step.configure({160, 671}));
    EXPECT_FALSE(step.configure({std::numeric_limits<size_t>::max(), 1000}));
    ASSERT_TRUE(step.configure({160, 672}));
    EXPECT_EQ(step.getInputSampleCount(), 672u);
    EXPECT_FALSE(step.configure({160, 1}));
    EXPECT_EQ(step.getInputSampleCount(), 0u);
}

TEST(NemotronAudioStep, MatchesWholeStreamAcrossInputSplitsWrapAndEos) {
    for (const size_t chunk : {160u, 320u, 16000u}) {
        for (const size_t length : {0u, 159u, 160u, 161u, 320u, 321u, 1201u, 34013u}) {
            SCOPED_TRACE(chunk);
            SCOPED_TRACE(length);
            std::vector<float> audio(length);
            for (size_t i = 0; i < length; ++i)
                audio[i] = static_cast<float>(static_cast<int>(i % 29) - 14) / 16.0f;
            NemotronAudioStep step;
            ASSERT_TRUE(step.configure({chunk, chunk + 512}));
            // Deliberately unrelated source and destination wrap boundaries.
            opk::PcmRingBuffer source(127);
            source.clear(1000);
            std::vector<float> output(step.getInputSampleCount(), 9.0f);
            size_t emitted = 0;
            const auto drain = [&]() {
                while (step.hasReadyWindow()) {
                    const auto prepared = step.prepare(output);
                    ASSERT_TRUE(prepared);
                    EXPECT_EQ(prepared->startSample, 1000u + emitted);
                    const size_t valid = std::min(chunk, length - emitted) / 160 * 160;
                    EXPECT_EQ(prepared->validSampleCount, valid);
                    EXPECT_EQ(prepared->validFrameCount, valid / 160);
                    for (size_t i = 0; i < output.size(); ++i) {
                        const int64_t position = static_cast<int64_t>(emitted) - 256 + static_cast<int64_t>(i);
                        float expected = 0;
                        if (position >= 0 && static_cast<uint64_t>(position) < length) {
                            expected = audio[position];
                            if (position)
                                expected -= 0.97f * audio[position - 1];
                        }
                        ASSERT_FLOAT_EQ(output[i], expected) << "tensor sample " << i;
                    }
                    emitted += valid;
                }
            };
            size_t position = 0;
            while (position < length) {
                const size_t count = std::min({size_t{73}, length - position, step.availableInputSamples()});
                ASSERT_GT(count, 0u);
                ASSERT_TRUE(source.append(std::span(audio).subspan(position, count)));
                const auto input = source.latest(count);
                ASSERT_TRUE(input);
                ASSERT_TRUE(step.append(*input));
                position += count;
                drain();
            }
            step.finish();
            step.finish();
            drain();
            EXPECT_EQ(emitted / 160, length / 160);
            EXPECT_FALSE(step.hasReadyWindow());
            EXPECT_EQ(step.availableInputSamples(), 0u);
            const auto unchanged = output;
            EXPECT_FALSE(step.prepare(output));
            EXPECT_EQ(output, unchanged);
        }
    }
}

TEST(NemotronAudioStep, BackpressureAndInvalidDestinationPreservePendingAudio) {
    NemotronAudioStep step;
    ASSERT_TRUE(step.configure({160, 672}));
    opk::PcmRingBuffer source(1000);
    std::vector<float> samples(673, 1.0f);
    samples.back() = 0.5f;
    ASSERT_TRUE(source.append(samples));
    const auto first = source.window(0, 672);
    const auto next = source.window(672, 1);
    ASSERT_TRUE(first);
    ASSERT_TRUE(next);
    ASSERT_TRUE(step.append(*first));
    EXPECT_EQ(step.availableInputSamples(), 0u);
    EXPECT_FALSE(step.append(*next));
    std::vector<float> output(672, 9.0f);
    EXPECT_FALSE(step.prepare(std::span(output).first(671)));
    EXPECT_EQ(output, std::vector<float>(672, 9.0f));
    ASSERT_TRUE(step.prepare(output));
    EXPECT_FLOAT_EQ(output[256], 1.0f);
    EXPECT_EQ(step.availableInputSamples(), 0u); // Next window still starts at stream zero.
    ASSERT_TRUE(step.prepare(output));
    EXPECT_EQ(step.availableInputSamples(), 64u);
    ASSERT_TRUE(step.append(*next));
    step.finish();
    size_t tailFrames = 0;
    while (step.hasReadyWindow()) {
        const auto prepared = step.prepare(output);
        ASSERT_TRUE(prepared);
        tailFrames += prepared->validFrameCount;
        if (prepared->startSample == 480) {
            EXPECT_FLOAT_EQ(output[448], 0.5f - 0.97f);
        }
    }
    EXPECT_EQ(tailFrames, 2u);
}

TEST(NemotronAudioStep, RejectsGapsAndOverlapThenResetsAtNewOrigin) {
    NemotronAudioStep step;
    ASSERT_TRUE(step.configure({160, 672}));
    opk::PcmRingBuffer source(400);
    std::vector<float> samples(240, 1.0f);
    ASSERT_TRUE(source.append(samples));
    ASSERT_TRUE(step.append(*source.window(0, 80)));
    EXPECT_FALSE(step.append(*source.window(40, 80)));
    EXPECT_FALSE(step.append(*source.window(160, 80)));
    ASSERT_TRUE(step.append(*source.window(80, 80)));
    step.finish();
    EXPECT_FALSE(step.append(*source.window(160, 80)));
    std::vector<float> output(672);
    const auto first = step.prepare(output);
    ASSERT_TRUE(first);
    EXPECT_EQ(first->startSample, 0u);
    EXPECT_FLOAT_EQ(output[256], 1.0f);
    EXPECT_FLOAT_EQ(output[336], 1.0f - 0.97f);
    step.reset();
    ASSERT_TRUE(step.append(*source.window(80, 160)));
    step.finish();
    const auto restarted = step.prepare(output);
    ASSERT_TRUE(restarted);
    EXPECT_EQ(restarted->startSample, 80u);
    EXPECT_FLOAT_EQ(output[256], 1.0f); // Previous stream's predecessor was discarded.
}

} // namespace
