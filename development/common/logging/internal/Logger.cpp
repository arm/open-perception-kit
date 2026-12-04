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

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

namespace opk::log {

Logger::Logger(Targets targets)
    : m_targets(std::move(targets)), m_worker(&Logger::processRecords, this) {}

Logger::~Logger() {
    {
        std::lock_guard lock(m_bufferMutex);
        m_stopRequested = true;
    }
    m_recordsAvailable.notify_one();
    m_worker.join();
}

void Logger::write(const Level level,
                   std::string &&message,
                   const std::shared_ptr<const StageContext> &stage) {
    {
        std::lock_guard lock(m_bufferMutex);
        const auto timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count();
        m_records[m_nextSequence % BufferCapacity] = {
            level, std::move(message), timestampMs, stage};
        ++m_nextSequence;
        // If the producer lapped dispatch, the oldest pending record has been overwritten.
        m_nextDispatchSequence = std::max(m_nextDispatchSequence, oldestRetainedSequence());
    }
    m_recordsAvailable.notify_one();
}

std::vector<TargetType> Logger::getEnabledTargets() {
    std::lock_guard lock(m_targetsMutex);
    std::vector<TargetType> enabledTargets;
    enabledTargets.reserve(m_targets.size());
    for (const auto &target : m_targets) {
        if (target->isEnabled()) {
            enabledTargets.push_back(target->getType());
        }
    }
    return enabledTargets;
}

bool Logger::setTargetState(TargetType type, bool enabled) {
    std::lock_guard lock(m_targetsMutex);
    const auto matchingTarget =
        std::find_if(m_targets.begin(), m_targets.end(), [type](const auto &target) {
            return target->getType() == type;
        });
    if (matchingTarget == m_targets.end()) {
        return false;
    }
    (*matchingTarget)->setEnabled(enabled);
    return true;
}

void Logger::flush() {
    std::unique_lock bufferLock(m_bufferMutex);
    const std::uint64_t boundary = m_nextSequence;
    m_recordsProcessed.wait(bufferLock,
                            [this, boundary] { return recordsBeforeBoundaryProcessed(boundary); });
    bufferLock.unlock();

    std::lock_guard targetsLock(m_targetsMutex);
    flushEnabledTargets();
}

ReplayBatch Logger::readReplay(const std::optional<std::uint64_t> nextSequence,
                               const std::size_t maxRecords,
                               const std::size_t maxMessageBytes) {
    std::scoped_lock lock(m_bufferMutex);
    const auto oldest = oldestRetainedSequence();
    ReplayBatch batch{.nextSequence = nextSequence.value_or(oldest),
                      .endSequence = m_nextSequence,
                      .reset = !nextSequence,
                      .records = {}};
    if (maxRecords == 0 || batch.nextSequence >= m_nextSequence) {
        return batch;
    }

    if (batch.nextSequence < oldest) {
        const auto newestBatchStart =
            m_nextSequence - std::min<std::uint64_t>(maxRecords, m_nextSequence);
        const auto resume = std::max(oldest, newestBatchStart);
        batch.droppedRecords = resume - batch.nextSequence;
        batch.nextSequence = resume;
    }

    const auto start = batch.nextSequence;
    const auto count = std::min<std::uint64_t>(maxRecords, m_nextSequence - start);
    batch.records.reserve(count);
    for (auto sequence = start; sequence < start + count; ++sequence) {
        const auto &record = m_records[sequence % BufferCapacity];
        batch.records.push_back({sequence,
                                 record.m_level,
                                 record.m_timestampMs,
                                 record.m_message.substr(0, maxMessageBytes),
                                 record.m_stage});
    }
    batch.nextSequence = start + count;
    return batch;
}

std::uint64_t Logger::oldestRetainedSequence() const {
    return m_nextSequence - std::min<std::uint64_t>(m_nextSequence, BufferCapacity);
}

bool Logger::recordsBeforeBoundaryProcessed(std::uint64_t boundary) const {
    const bool earlierRecordInFlight = m_recordInProgress && m_inFlightSequence < boundary;
    return !earlierRecordInFlight && m_nextDispatchSequence >= boundary;
}

void Logger::processRecords() {
    while (true) {
        std::unique_lock bufferLock(m_bufferMutex);
        m_recordsAvailable.wait(bufferLock, [this] {
            return m_stopRequested || m_nextDispatchSequence < m_nextSequence;
        });
        // Drain pending records before shutdown.
        if (m_nextDispatchSequence == m_nextSequence) {
            break;
        }

        const Record record = m_records[m_nextDispatchSequence % BufferCapacity];
        m_recordInProgress = true;
        m_inFlightSequence = m_nextDispatchSequence++;
        bufferLock.unlock();

        writeToEnabledTargets(record);

        bufferLock.lock();
        m_recordInProgress = false;
        bufferLock.unlock();
        m_recordsProcessed.notify_all();
    }

    std::lock_guard targetsLock(m_targetsMutex);
    flushEnabledTargets();
}

void Logger::writeToEnabledTargets(const Record &record) {
    std::lock_guard lock(m_targetsMutex);
    for (auto &target : m_targets) {
        if (!target->isEnabled()) {
            continue;
        }
        try {
            target->write(record);
        } catch (const std::exception &) {
            target->setEnabled(false);
        } catch (...) {
            target->setEnabled(false);
        }
    }
}

void Logger::flushEnabledTargets() {
    for (auto &target : m_targets) {
        if (!target->isEnabled()) {
            continue;
        }
        try {
            target->flush();
        } catch (const std::exception &) {
            target->setEnabled(false);
        } catch (...) {
            target->setEnabled(false);
        }
    }
}

} // namespace opk::log
