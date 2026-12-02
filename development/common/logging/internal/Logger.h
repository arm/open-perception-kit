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

#pragma once

#include "LogReplay.h"
#include "Targets.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace opk::log {

class Logger {
  public:
    static constexpr std::size_t BufferCapacity = 1024;

    explicit Logger(Targets targets);
    ~Logger();

    Logger(const Logger &) = delete;
    Logger &operator=(const Logger &) = delete;
    Logger(Logger &&) = delete;
    Logger &operator=(Logger &&) = delete;

    void write(const Level level,
               std::string &&message,
               const std::shared_ptr<const StageContext> &stage = {});
    std::vector<TargetType> getEnabledTargets();
    bool setTargetState(TargetType type, bool enabled);
    ReplayBatch readReplay(const std::optional<std::uint64_t> nextSequence,
                           const std::size_t maxRecords,
                           const std::size_t maxMessageBytes);

    /// Waits until every record accepted before this call has been dispatched or overwritten by
    /// the drop-oldest buffer policy, then flushes the enabled targets. A sequence boundary is used
    /// instead of waiting for an empty buffer so concurrent producers cannot extend the wait
    /// indefinitely. Records accepted after the initial boundary set by this function will not be
    /// flushed.
    void flush();

  private:
    std::uint64_t oldestRetainedSequence() const;
    // Return true if the records before the boundary parameter are all written out to the log
    // targets.
    bool recordsBeforeBoundaryProcessed(std::uint64_t boundary) const;
    // The function executed by the worker
    void processRecords();
    void writeToEnabledTargets(const Record &record);
    void flushEnabledTargets();

    // Protects the circular buffer, sequence numbers, in-flight record state, and stop request.
    // Producers, flush callers, the worker, and the destructor each release their own lock.
    // A condition-variable wait temporarily unlocks this mutex and reacquires it before returning.
    std::mutex m_bufferMutex;

    // The worker waits here until write() adds a record or the destructor requests shutdown.
    // write() and the destructor notify after updating the protected state.
    std::condition_variable m_recordsAvailable;

    // flush() callers wait with the help of this condition variable until records before their
    // sequence boundary are no longer pending in the processRecords function. The worker notifies
    // all waiters after it finishes dispatching each in-flight record.
    std::condition_variable m_recordsProcessed;

    // Buffer for the logs
    std::array<Record, BufferCapacity> m_records;

    // Dispatch advances independently of retention. A slot is reused after one lap of the ring.
    std::uint64_t m_nextDispatchSequence{0};
    std::uint64_t m_nextSequence{0};
    bool m_recordInProgress{false};
    std::uint64_t m_inFlightSequence{0};
    bool m_stopRequested{false};

    // Protects target enabled states and serializes target write and flush operations. API callers
    // lock it to inspect or change target state and during flush; the worker locks it during
    // dispatch and shutdown flush. Each thread releases its own lock.
    std::mutex m_targetsMutex;
    Targets m_targets;
    std::thread m_worker;
};

} // namespace opk::log
