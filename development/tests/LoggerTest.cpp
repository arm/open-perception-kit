/*
 * SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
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

#include "Logger.h"
#include "ConsoleOutputs.h"

#include <gtest/gtest.h>

#include <array>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

struct TargetState {
    std::mutex mutex;
    std::condition_variable condition;
    std::vector<std::string> messages;
    bool blockFirstWrite{false};
    bool firstWriteStarted{false};
    bool releaseFirstWrite{false};
    bool failFirstWrite{false};
    bool failFlush{false};
    std::size_t flushCount{0};
};

class RecordingTarget final : public opk::log::Target {
  public:
    RecordingTarget(opk::log::TargetType type, std::shared_ptr<TargetState> state)
        : Target(type, true), m_state(std::move(state)) {}

    void write(const opk::log::Record &record) override {
        std::unique_lock lock(m_state->mutex);
        if (m_state->messages.empty() && m_state->blockFirstWrite) {
            m_state->firstWriteStarted = true;
            m_state->condition.notify_all();
            m_state->condition.wait(lock, [this] { return m_state->releaseFirstWrite; });
        }
        if (m_state->failFirstWrite) {
            m_state->failFirstWrite = false;
            throw std::runtime_error("target failure");
        }
        m_state->messages.push_back(record.m_message);
    }

    void flush() override {
        std::lock_guard lock(m_state->mutex);
        if (m_state->failFlush) {
            throw std::runtime_error("flush failure");
        }
        ++m_state->flushCount;
    }

  private:
    std::shared_ptr<TargetState> m_state;
};

std::unique_ptr<opk::log::Target> makeTarget(opk::log::TargetType type,
                                             const std::shared_ptr<TargetState> &state) {
    return std::make_unique<RecordingTarget>(type, state);
}

void waitForFirstWrite(const std::shared_ptr<TargetState> &state) {
    std::unique_lock lock(state->mutex);
    state->condition.wait(lock, [&state] { return state->firstWriteStarted; });
}

void releaseFirstWrite(const std::shared_ptr<TargetState> &state) {
    {
        std::lock_guard lock(state->mutex);
        state->releaseFirstWrite = true;
    }
    state->condition.notify_all();
}

} // namespace

TEST(Logger, FlushWaitsForAcceptedRecordsAndFlushesTargets) {
    auto state = std::make_shared<TargetState>();
    opk::log::Targets targets;
    targets.push_back(makeTarget(opk::log::TargetType::Stdout, state));
    opk::log::Logger logger(std::move(targets));

    logger.write(opk::log::Level::Info, "first");
    logger.write(opk::log::Level::Info, "second");
    logger.flush();

    std::lock_guard lock(state->mutex);
    EXPECT_EQ(state->messages, (std::vector<std::string>{"first", "second"}));
    EXPECT_EQ(state->flushCount, 1U);
}

TEST(Logger, FullBufferDropsOldestBufferedRecord) {
    auto state = std::make_shared<TargetState>();
    state->blockFirstWrite = true;
    opk::log::Targets targets;
    targets.push_back(makeTarget(opk::log::TargetType::Stdout, state));
    opk::log::Logger logger(std::move(targets));

    logger.write(opk::log::Level::Info, "in flight");
    waitForFirstWrite(state);
    for (std::size_t index = 0; index <= opk::log::Logger::BufferCapacity; ++index) {
        logger.write(opk::log::Level::Info, std::to_string(index));
    }
    releaseFirstWrite(state);
    logger.flush();

    std::lock_guard lock(state->mutex);
    ASSERT_EQ(state->messages.size(), opk::log::Logger::BufferCapacity + 1);
    EXPECT_EQ(state->messages.front(), "in flight");
    EXPECT_EQ(state->messages[1], "1");
    EXPECT_EQ(state->messages.back(), std::to_string(opk::log::Logger::BufferCapacity));
}

TEST(Logger, ReplayReadsDispatchedRecordsAndTruncatesMessages) {
    const auto state = std::make_shared<TargetState>();
    opk::log::Targets targets;
    targets.push_back(makeTarget(opk::log::TargetType::Stdout, state));
    opk::log::Logger logger(std::move(targets));
    constexpr auto capacity = opk::log::Logger::BufferCapacity;

    const auto empty = logger.readReplay(std::nullopt, 4, 100);
    EXPECT_TRUE(empty.reset);
    EXPECT_EQ(empty.droppedRecords, 0U);
    EXPECT_TRUE(empty.records.empty());
    EXPECT_EQ(empty.nextSequence, 0U);
    EXPECT_EQ(empty.endSequence, 0U);

    for (std::size_t index = 0; index < capacity; ++index) {
        logger.write(opk::log::Level::Notice, std::to_string(index));
    }
    logger.flush();
    const auto first = logger.readReplay(std::nullopt, 2, 100);
    ASSERT_EQ(first.records.size(), 2U);
    EXPECT_TRUE(first.reset);
    EXPECT_EQ(first.droppedRecords, 0U);
    EXPECT_EQ(first.nextSequence, 2U);
    EXPECT_EQ(first.endSequence, capacity);
    EXPECT_EQ(first.records[0].sequence, 0U);
    EXPECT_EQ(first.records[0].message, "0");
    EXPECT_EQ(first.records[0].level, opk::log::Level::Notice);
    EXPECT_GT(first.records[0].timestampMs, 0);
    EXPECT_EQ(logger.readReplay(0, 1, 100).records.front().timestampMs,
              first.records[0].timestampMs);

    for (std::size_t index = 0; index < 3; ++index) {
        logger.write(opk::log::Level::Error, "after wrap " + std::to_string(index));
    }
    logger.flush();

    const auto wrapped = logger.readReplay(first.nextSequence, capacity + 1, 12);
    ASSERT_EQ(wrapped.records.size(), capacity);
    EXPECT_FALSE(wrapped.reset);
    EXPECT_EQ(wrapped.droppedRecords, 1U);
    EXPECT_EQ(wrapped.records.front().message, "3");
    EXPECT_EQ(wrapped.records.front().sequence, 3U);
    EXPECT_EQ(wrapped.records.back().message, "after wrap 2");
    EXPECT_EQ(wrapped.nextSequence, capacity + 3);
    const auto resubscribed = logger.readReplay(std::nullopt, 2, 100);
    ASSERT_EQ(resubscribed.records.size(), 2U);
    EXPECT_TRUE(resubscribed.reset);
    EXPECT_EQ(resubscribed.droppedRecords, 0U);
    EXPECT_EQ(resubscribed.records[0].message, "3");
    EXPECT_EQ(resubscribed.records[1].message, "4");
    const auto capped = logger.readReplay(wrapped.nextSequence - 1, 1, 5);
    ASSERT_EQ(capped.records.size(), 1U);
    EXPECT_EQ(capped.records.front().message, "after");
    const auto current = logger.readReplay(wrapped.nextSequence, 4, 100);
    EXPECT_TRUE(current.records.empty());
    EXPECT_FALSE(current.reset);
    EXPECT_EQ(current.droppedRecords, 0U);

    std::scoped_lock lock(state->mutex);
    ASSERT_EQ(state->messages.size(), capacity + 3);
    EXPECT_EQ(state->messages.front(), "0");
    EXPECT_EQ(state->messages.back(), "after wrap 2");
}

TEST(Logger, ReplayDeliversNewestBatchOnConsecutiveOverruns) {
    opk::log::Logger logger(opk::log::Targets{});
    constexpr std::size_t batchSize = 64;
    constexpr std::size_t writesPerTick = opk::log::Logger::BufferCapacity + 23;
    logger.write(opk::log::Level::Info, "0");
    const auto initial = logger.readReplay(std::nullopt, batchSize, 1024);
    ASSERT_EQ(initial.nextSequence, 1U);

    auto cursor = initial.nextSequence;
    std::size_t written = 1;
    for (int tick = 0; tick < 3; ++tick) {
        SCOPED_TRACE(tick);
        for (std::size_t index = 0; index < writesPerTick; ++index) {
            logger.write(opk::log::Level::Info, std::to_string(written++));
        }

        const auto zero = logger.readReplay(cursor, 0, 1024);
        EXPECT_EQ(zero.nextSequence, cursor);
        EXPECT_FALSE(zero.reset);
        EXPECT_EQ(zero.droppedRecords, 0U);
        EXPECT_TRUE(zero.records.empty());

        const auto batch = logger.readReplay(cursor, batchSize, 1024);
        ASSERT_EQ(batch.records.size(), batchSize);
        EXPECT_FALSE(batch.reset);
        EXPECT_EQ(batch.droppedRecords, writesPerTick - batchSize);
        EXPECT_EQ(batch.nextSequence, written);
        for (std::size_t index = 0; index < batchSize; ++index) {
            EXPECT_EQ(batch.records[index].message, std::to_string(written - batchSize + index));
        }
        cursor = batch.nextSequence;
    }
}

TEST(Logger, ReplayDrainsRecoverableBurstInOrder) {
    opk::log::Logger logger(opk::log::Targets{});
    constexpr std::size_t batchSize = 64;
    constexpr std::size_t tailSize = 17;
    logger.write(opk::log::Level::Info, "0");
    const auto initial = logger.readReplay(std::nullopt, batchSize, 1024);
    ASSERT_EQ(initial.nextSequence, 1U);

    for (std::size_t sequence = 1; sequence <= 2 * batchSize + tailSize; ++sequence) {
        logger.write(opk::log::Level::Info, std::to_string(sequence));
    }

    auto cursor = initial.nextSequence;
    for (const auto expectedSize : {batchSize, batchSize, tailSize}) {
        const auto batch = logger.readReplay(cursor, batchSize, 1024);
        ASSERT_EQ(batch.records.size(), expectedSize);
        EXPECT_FALSE(batch.reset);
        EXPECT_EQ(batch.droppedRecords, 0U);
        EXPECT_EQ(batch.nextSequence, cursor + expectedSize);
        for (std::size_t index = 0; index < expectedSize; ++index) {
            EXPECT_EQ(batch.records[index].message, std::to_string(cursor + index));
        }
        cursor = batch.nextSequence;
    }

    const auto current = logger.readReplay(cursor, batchSize, 1024);
    EXPECT_EQ(current.nextSequence, cursor);
    EXPECT_FALSE(current.reset);
    EXPECT_EQ(current.droppedRecords, 0U);
    EXPECT_TRUE(current.records.empty());
}

TEST(Logger, FailureDisablesOnlyTheFailingTarget) {
    auto failingState = std::make_shared<TargetState>();
    failingState->failFirstWrite = true;
    auto healthyState = std::make_shared<TargetState>();
    opk::log::Targets targets;
    targets.push_back(makeTarget(opk::log::TargetType::Stdout, failingState));
    targets.push_back(makeTarget(opk::log::TargetType::Stderr, healthyState));
    opk::log::Logger logger(std::move(targets));

    logger.write(opk::log::Level::Info, "first");
    logger.write(opk::log::Level::Info, "second");
    logger.flush();

    EXPECT_EQ(logger.getEnabledTargets(), std::vector{opk::log::TargetType::Stderr});
    std::lock_guard lock(healthyState->mutex);
    EXPECT_EQ(healthyState->messages, (std::vector<std::string>{"first", "second"}));
}

TEST(Logger, FlushFailureDisablesOnlyTheFailingTarget) {
    auto failingState = std::make_shared<TargetState>();
    failingState->failFlush = true;
    auto healthyState = std::make_shared<TargetState>();
    opk::log::Targets targets;
    targets.push_back(makeTarget(opk::log::TargetType::Stdout, failingState));
    targets.push_back(makeTarget(opk::log::TargetType::Stderr, healthyState));
    opk::log::Logger logger(std::move(targets));

    logger.flush();

    EXPECT_EQ(logger.getEnabledTargets(), std::vector{opk::log::TargetType::Stderr});
    std::lock_guard lock(healthyState->mutex);
    EXPECT_EQ(healthyState->flushCount, 1U);
}

TEST(ConsoleOutput, ReportsStreamFlushFailure) {
    std::FILE *stream = std::fopen("/dev/full", "w");
    if (stream == nullptr) {
        GTEST_SKIP() << "/dev/full is unavailable";
    }

    std::array<char, BUFSIZ> streamBuffer{};
    EXPECT_EQ(std::setvbuf(stream, streamBuffer.data(), _IOFBF, streamBuffer.size()), 0);
    EXPECT_GE(std::fputs("buffered record", stream), 0);
    opk::log::ConsoleOutput output(opk::log::TargetType::Stdout, true, stream);

    EXPECT_THROW(output.flush(), std::system_error);
    EXPECT_EQ(std::fclose(stream), 0);
}

TEST(Logger, DestructorDrainsAndFlushesBufferedRecords) {
    auto state = std::make_shared<TargetState>();
    {
        opk::log::Targets targets;
        targets.push_back(makeTarget(opk::log::TargetType::Stdout, state));
        opk::log::Logger logger(std::move(targets));
        logger.write(opk::log::Level::Info, "remaining");
    }

    std::lock_guard lock(state->mutex);
    EXPECT_EQ(state->messages, std::vector<std::string>{"remaining"});
    EXPECT_EQ(state->flushCount, 1U);
}
