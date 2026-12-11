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

#ifndef OPK_GENERIC_AUDIO_PREPROCESS_OP_H
#define OPK_GENERIC_AUDIO_PREPROCESS_OP_H

#include "op/Op.h"
#include "preproc/GenericAudioTensorBuilder.h"

namespace opk::stdop {

/// Converts one scheduled mono Float32 16 kHz PCM window for the next inference Op.
/// Attributes: inputAudioSourceName (pipelineAudioData), inputAudioTensorIndex
/// (auto-detect a unique AudioPcm/AudioLogMel input when omitted or -1).
/// contextSampleCount prepends retained history, zero-initialized on discontinuities.
/// pcmPadding adds zeros around prepared PCM; tensor size includes padding, while
/// required audio samples exclude it. Requires Float32-aligned output and no context,
/// window normalization or logMel; may be combined with preEmphasis.
/// preEmphasis optionally filters PCM with a coefficient in [0,1]; requires contiguous,
/// non-overlapping windows, Float32-aligned output and no context, normalization or logMel.
/// logMel selects the configured HTK frontend; resampling remains owned by opkinfer.
class GenericAudioPreprocessOp : public opk::op::Op, public opk::op::OpInterfaceAudioPreprocessor {
  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override;
    opk::Result<void> bind(const size_t index, const std::vector<opk::op::Op *> &ops) override;
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override;

    size_t getRequiredAudioSamples() const override {
        return tensorBuilder.getRequiredAudioSamples();
    }

  private:
    preproc::GenericAudioTensorBuilder tensorBuilder;
    std::string inputAudioSourceName = "pipelineAudioData";
    size_t inputAudioTensorIndex = opk::InvalidTensorIndex;
    const opk::op::OpInterfaceInference *inference = nullptr;
    size_t boundAudioTensorIndex = opk::InvalidTensorIndex;
};

} // namespace opk::stdop

#endif // OPK_GENERIC_AUDIO_PREPROCESS_OP_H
