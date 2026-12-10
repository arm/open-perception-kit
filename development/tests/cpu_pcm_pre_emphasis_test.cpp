#include "preproc/CpuPcmPreEmphasis.h"

#include <array>
#include <span>
#include <gtest/gtest.h>

namespace {

using opk::stdop::preproc::CpuPcmPreEmphasis;

TEST(CpuPcmPreEmphasis, MatchesKnownValues) {
    const CpuPcmPreEmphasis filter(0.97f);
    const std::array<float, 4> samples{1.0f, 0.5f, 0.0f, -0.5f};
    const std::array<float, 4> expected{1.0f, -0.47f, -0.485f, -0.5f};

    opk::PcmRingBuffer ring(samples.size());
    ASSERT_TRUE(ring.append(samples));

    std::array<float, 4> output{};
    ASSERT_TRUE(filter.process(ring.view(), output, std::nullopt));

    for (size_t i = 0; i < output.size(); ++i) {
        EXPECT_NEAR(output[i], expected[i], 1e-6f);
    }
}

TEST(CpuPcmPreEmphasis, SplitProcessingMatchesWholeWindow) {
    const CpuPcmPreEmphasis filter(0.97f);
    const std::array<float, 6> samples{
        0.8f, -0.3f, 0.2f, 0.9f, -0.5f, 0.1f
    };

    opk::PcmRingBuffer ring(samples.size());
    ASSERT_TRUE(ring.append(samples));

    std::array<float, 6> whole{};
    ASSERT_TRUE(filter.process(ring.view(), whole, std::nullopt));

    // Exercise every possible boundary between two nonempty pieces.
    for (size_t split = 1; split < samples.size(); ++split) {
        SCOPED_TRACE(split);

        const auto first = ring.window(0, split);
        const auto second = ring.window(split, samples.size() - split);
        ASSERT_TRUE(first);
        ASSERT_TRUE(second);

        std::array<float, 6> output{};
        const std::span<float> destination(output);

        ASSERT_TRUE(filter.process(
            *first, destination.first(split), std::nullopt));
        ASSERT_TRUE(filter.process(
            *second, destination.subspan(split), samples[split - 1]));

        for (size_t i = 0; i < output.size(); ++i) {
            EXPECT_FLOAT_EQ(output[i], whole[i]);
        }
    }
}

TEST(CpuPcmPreEmphasis, HandlesWrappedPcm) {
    const CpuPcmPreEmphasis filter(0.97f);
    const std::array<float, 6> samples{
        0.8f, -0.3f, 0.2f, 0.9f, -0.5f, 0.1f
    };
    const std::array<float, 6> expected{
        0.8f, -1.076f, 0.491f, 0.706f, -1.373f, 0.585f
    };

    // Advance the write position so the real samples cross the ring's end.
    opk::PcmRingBuffer ring(7);
    ASSERT_TRUE(ring.append(std::array<float, 4>{}));
    ASSERT_TRUE(ring.append(samples));

    const auto pcm = ring.latest(samples.size());
    ASSERT_TRUE(pcm);
    ASSERT_EQ(pcm->first().size(), 3u);
    ASSERT_EQ(pcm->second().size(), 3u);

    std::array<float, 6> output{};
    ASSERT_TRUE(filter.process(*pcm, output, std::nullopt));

    for (size_t i = 0; i < output.size(); ++i) {
        SCOPED_TRACE(i);
        EXPECT_NEAR(output[i], expected[i], 1e-6f);
    }
}

} // namespace
