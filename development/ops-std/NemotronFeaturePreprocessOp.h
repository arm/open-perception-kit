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
#include "preproc/NemotronFeatureBuffer.h"

namespace opk::stdop {

class NemotronCacheUpdateOp;

/// Buffered bridge from trimmed frontend output 0 to diar_step feature input 0.
/// An adjacent NemotronCacheUpdate supplies cache input. Feed contiguous 16 kHz frontend intervals;
/// reset on discontinuity. All retained features are owned by the buffer.
class NemotronFeaturePreprocessOp : public opk::op::Op,
                                    public opk::op::OpInterfaceBufferedStage,
                                    public opk::op::OpInterfaceCpuPreprocessor {
  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override;
    opk::Result<void> bind(const size_t index, const std::vector<opk::op::Op *> &ops) override;
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override;
    bool hasReadyOutput() const override;
    opk::Result<opk::op::OpSignal> drainOutput(opk::op::OpChainContext &context) override;
    void finishInput() override;
    void resetStream() override;

    /// Metadata of the last prepared window, for downstream cache/probability handling.
    const std::optional<preproc::NemotronFeatureBuffer::Window> &preparedWindow() const;
    size_t maxChunkEmbeddingFrames() const { return chunkFrames_ / 8; }

  private:
    std::optional<uint64_t> timestamp(const uint64_t sample) const;

    NemotronCacheUpdateOp *cacheUpdate_ = nullptr;
    preproc::NemotronFeatureBuffer buffer_;
    const opk::op::OpInterfaceInference *inference_ = nullptr;
    opk::op::OpInterfaceResizableInput *resizable_ = nullptr;
    opk::op::OpInterfaceSharedInput *shared_ = nullptr;
    size_t chunkFrames_ = 0;
    size_t maxInputFrames_ = 0;
    bool configured_ = false;
    bool discontinuityPending_ = true;
    std::optional<opk::InferenceInfo> origin_;
    std::optional<uint64_t> nextInputSample_;
    std::optional<uint64_t> timestampSample_;
    std::optional<uint64_t> timestampNs_;
    std::optional<preproc::NemotronFeatureBuffer::Window> prepared_;
};

} // namespace opk::stdop
