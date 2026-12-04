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

#include "LogTypes.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace opk::log {

struct StageContext {
    std::uint64_t pipelineId;
    std::string stageId;
};

// Applies the stage to synchronous OPK log calls on the current thread.
class ScopedStageLog {
  public:
    explicit ScopedStageLog(std::shared_ptr<const StageContext> stage);
    ~ScopedStageLog();
    ScopedStageLog(const ScopedStageLog &) = delete;
    ScopedStageLog &operator=(const ScopedStageLog &) = delete;

  private:
    std::shared_ptr<const StageContext> m_previous;
};

struct ReplayRecord {
    std::uint64_t sequence;
    Level level;
    std::int64_t timestampMs;
    std::string message;
    std::shared_ptr<const StageContext> stage;
};

struct ReplayBatch {
    std::uint64_t nextSequence{0};
    std::uint64_t endSequence{0}; // Exclusive end of the ring at the time of this read.
    bool reset{false};
    std::uint64_t droppedRecords{0};
    std::vector<ReplayRecord> records;
};

// A missing sequence starts at the oldest retained record. An overwritten sequence skips to the
// newest batch and reports how many records were skipped.
ReplayBatch readReplay(const std::optional<std::uint64_t> nextSequence,
                       const std::size_t maxRecords,
                       const std::size_t maxMessageBytes);

} // namespace opk::log
