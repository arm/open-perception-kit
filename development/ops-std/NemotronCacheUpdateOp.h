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
#include "preproc/NemotronSpeakerCache.h"
#include "preproc/NemotronFeatureBuffer.h"

namespace opk::stdop {

/// Must immediately follow the inference adjacent to NemotronFeaturePreprocess.
/// Owns AOSC state; feature preparation fills input 1 through prepareInput().
/// process() consumes output 0 (embeddings) and output 2 (pooled probabilities)
/// exactly once per prepared window, leaving all output views untouched.
class NemotronCacheUpdateOp : public opk::op::Op {
  public:
    struct Step {
        size_t cachedFrames;
        size_t validFeatureFrames;
        size_t inputEmbeddingFrames;
    };
    opk::Result<void> configure(const opk::AttributeMap &attributes) override;
    opk::Result<void> bind(const size_t index, const std::vector<opk::op::Op *> &ops) override;
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override;

    opk::Result<void> prepareInput(const preproc::NemotronFeatureBuffer::Window &window);
    void resetCache();
    /// Input metadata survives update, for later probability slicing using the OLD cache length.
    const std::optional<Step> &preparedStep() const { return step_; }
    bool hasCompletedStep() const { return step_.has_value() && !pending_; }
    size_t cachedFrames() const { return cache_.cachedFrames(); }

  private:
    preproc::NemotronSpeakerCache cache_;
    preproc::NemotronSpeakerCache::Config config_{};
    std::array<float, 512> silence_{};
    bool configured_ = false;
    bool pending_ = false;
    std::optional<Step> step_;
    const opk::op::OpInterfaceInference *inference_ = nullptr;
    opk::op::OpInterfaceResizableInput *resizable_ = nullptr;
    opk::op::OpInterfaceSharedInput *shared_ = nullptr;
};

} // namespace opk::stdop
