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

#include "op/Op.h"
#include "NemotronCacheUpdateOp.h"

namespace opk::stdop {

/// Immediately after NemotronCacheUpdate. Keeps output index 1/name "probs";
/// replaces only its view with [1, validFeatureFrames, 8], without copying values.
/// Output indices 0 and 2 retain their original views. Consume before next inference.
class NemotronProbabilityTrimOp : public opk::op::Op {
  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override;
    opk::Result<void> bind(const size_t index, const std::vector<opk::op::Op *> &ops) override;
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override;

  private:
    void logSpeakers(const opk::op::OpChainContext &context) const;
    bool log_ = false;
    const NemotronCacheUpdateOp *cacheUpdate_ = nullptr;
};

} // namespace opk::stdop
