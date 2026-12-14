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
#include "preproc/NemotronAudioStep.h"

namespace opk::stdop {

/// First Op in a streaming audio chain, immediately before diar_frontend inference.
/// Consumes new pipelineAudioData PCM; empty views drain previously buffered audio.
/// Returns AbortChain until a frontend window is ready. Finite PCM is a caller precondition.
class NemotronAudioPreprocessOp : public opk::op::Op,
                                 public opk::op::OpInterfaceAudioPreprocessor,
                                 public opk::op::OpInterfaceStreamingAudioPreprocessor,
                                 public opk::op::OpInterfaceCpuPreprocessor {
  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override;
    opk::Result<void> bind(const size_t index, const std::vector<opk::op::Op *> &ops) override;
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override;

    size_t getRequiredAudioSamples() const override;
    bool hasReadyAudioWindow() const override;
    void finishAudioStream() override;
    void resetAudioStream() override;

  private:
    void captureTimestampAnchor(const opk::PcmRingBuffer::View &pcm,
                               const opk::AudioInferenceMetadata &audio);
    std::optional<uint64_t> timestamp(const uint64_t position) const;

    preproc::NemotronAudioStep step_;
    const opk::op::OpInterfaceInference *inference_ = nullptr;
    opk::op::OpInterfaceSharedInput *sharedInput_ = nullptr;
    size_t requestedIndex_ = opk::InvalidTensorIndex;

    size_t boundIndex_ = opk::InvalidTensorIndex;
    size_t chunkSamples_ = 0;

    bool configured_ = true;

    bool discontinuityPending_ = true;

    std::optional<uint64_t> timestampSample_;
    std::optional<uint64_t> timestampNs_;
};

} // namespace opk::stdop
