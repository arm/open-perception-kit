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

#include "NemotronAudioPreprocessOp.h"

#include <cstdint>

namespace opk::stdop {

opk::Result<void> NemotronAudioPreprocessOp::configure(const opk::AttributeMap &attributes) {
    inference_ = nullptr;
    sharedInput_ = nullptr;
    configured_ = false;

    resetAudioStream();

    if ((attributes.contains("inputAudioTensorIndex") && !attributes.at("inputAudioTensorIndex").isInt()) ||
        attributes.raw().size() > 1 ||
        (attributes.raw().size() == 1 && !attributes.contains("inputAudioTensorIndex")))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Invalid NemotronAudioPreprocess attributes"));

    const auto index = attributes.getIntOrDefault("inputAudioTensorIndex", -1);
    if (index < -1 || index >= static_cast<int64_t>(opk::MaxTensorCount))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Invalid audio tensor index"));

    requestedIndex_ = index == -1 ? opk::InvalidTensorIndex : static_cast<size_t>(index);
    configured_ = true;

    return {};
}

opk::Result<void> NemotronAudioPreprocessOp::bind(const size_t index,
                                                 const std::vector<opk::op::Op *> &ops) {
    inference_ = nullptr;
    sharedInput_ = nullptr;
    chunkSamples_ = 0;

    resetAudioStream();

    if (!configured_ || index != 0 || ops.size() < 2 || !ops[1])
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                        "NemotronAudioPreprocess must start the chain immediately before inference"));

    const auto *const inference = ops[1]->as<opk::op::OpInterfaceInference>();
    if (!inference)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Missing frontend inference Op"));

    const auto &inputs = inference->getModel().inputs;
    size_t selected = requestedIndex_;
    if (selected == opk::InvalidTensorIndex) {
        for (size_t i = 0; i < inputs.size(); ++i) {
            if (inputs[i].dataKind != opk::DataKind::AudioPcm)
                continue;

            if (selected != opk::InvalidTensorIndex)
                return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Select one frontend audio input"));
            selected = i;
        }
    }

    if (selected >= inputs.size() || selected >= opk::MaxTensorCount)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Cannot find frontend audio input"));

    const auto &input = inputs[selected];
    const auto &shape = input.shape;
    if (input.dataKind != opk::DataKind::AudioPcm || input.valueType != opk::Dtype::Float32 ||
        input.matchShapeOutputIndex != opk::InvalidTensorIndex || !shape.rank || shape.rank > 8)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Frontend requires fixed Float32 AudioPcm"));

    for (size_t i = 0; i < shape.rank; ++i) {
        if (shape.dims[i] <= 0 || (i + 1 < shape.rank && shape.dims[i] != 1))
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Invalid frontend audio dimensions"));
    }
    const size_t samples = static_cast<size_t>(shape.dims[shape.rank - 1]);
    constexpr size_t padding = 2 * preproc::NemotronAudioStep::contextSamples;
    if (samples <= padding || samples - padding > 960000)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Frontend chunk must fit the audio scheduler"));

    const size_t chunk = samples - padding;

    // One incoming chunk may arrive while the preceding chunk is awaiting right context.
    if (const auto result = step_.configure({chunk, 2 * chunk + padding}); !result)
        return tl::unexpected(result.error());

    chunkSamples_ = chunk;
    boundIndex_ = selected;
    inference_ = inference;
    sharedInput_ = ops[1]->as<opk::op::OpInterfaceSharedInput>();

    return {};
}

size_t NemotronAudioPreprocessOp::getRequiredAudioSamples() const {
    return inference_ ? chunkSamples_ : 0;
}

bool NemotronAudioPreprocessOp::hasReadyAudioWindow() const {
    return inference_ && step_.hasReadyWindow();
}

void NemotronAudioPreprocessOp::finishAudioStream() { step_.finish(); }

void NemotronAudioPreprocessOp::resetAudioStream() {
    step_.reset();
    timestampSample_.reset();
    timestampNs_.reset();
    discontinuityPending_ = true;
}

void NemotronAudioPreprocessOp::captureTimestampAnchor(const opk::PcmRingBuffer::View &pcm,
                                                      const opk::AudioInferenceMetadata &audio) {
    if (!timestampSample_ && audio.windowStartTimestampNs) {
        timestampSample_ = pcm.beginPosition();
        timestampNs_ = audio.windowStartTimestampNs;
    }
}

std::optional<uint64_t> NemotronAudioPreprocessOp::timestamp(const uint64_t position) const {
    if (!timestampSample_ || !timestampNs_)
        return std::nullopt;

    const bool later = position >= *timestampSample_;
    const auto samples = later ? position - *timestampSample_ : *timestampSample_ - position;
    if (samples > UINT64_MAX / 62500)
        return std::nullopt;

    const auto offset = samples * 62500;
    if (later) {
        if (offset > UINT64_MAX - *timestampNs_)
            return std::nullopt;
        return *timestampNs_ + offset;
    }

    if (offset > *timestampNs_)
        return std::nullopt;

    return *timestampNs_ - offset;
}

opk::Result<opk::op::OpSignal> NemotronAudioPreprocessOp::process(opk::op::OpChainContext &context) {
    context.audioFrontendFrameCount.reset();
    context.inferenceOutputTensorCount = 0;
    auto &audio = context.inferenceInfo.audio;
    audio.pcmRms.reset(); // The input delivery interval may differ from the emitted interval.
    if (!inference_)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "NemotronAudioPreprocess is not bound"));

    const auto *const pcm = context.getPcmView("pipelineAudioData");
    if (!pcm || audio.hopSampleCount != chunkSamples_)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Nemotron requires non-overlapping scheduled PCM chunks"));

    if (sharedInput_) {
        if (const auto owned = sharedInput_->setOwnedInputStorage(boundIndex_); !owned)
            return tl::unexpected(owned.error());
    }

    auto *const destination = inference_->getTensorDataAddress(boundIndex_);
    if (!destination || reinterpret_cast<std::uintptr_t>(destination) % alignof(float) != 0)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Frontend input must be writable and Float32-aligned"));

    if (audio.discontinuity)
        resetAudioStream();
    if (!pcm->empty()) {
        if (const auto appended = step_.append(*pcm); !appended)
            return tl::unexpected(appended.error());
        captureTimestampAnchor(*pcm, audio);
    }

    if (!step_.hasReadyWindow())
        return opk::op::OpSignal::AbortChain;

    const auto prepared = step_.prepare({reinterpret_cast<float *>(destination), step_.getInputSampleCount()});
    if (!prepared)
        return tl::unexpected(prepared.error());

    audio.sampleRateHz = opk::PcmRingBuffer::frequency;
    audio.windowStartSample = prepared->startSample;
    audio.windowEndSample = prepared->startSample + prepared->validSampleCount;
    audio.windowStartTimestampNs = timestamp(audio.windowStartSample);
    audio.windowEndTimestampNs = timestamp(audio.windowEndSample);
    audio.discontinuity = discontinuityPending_;

    discontinuityPending_ = false;

    context.audioFrontendFrameCount = prepared->validFrameCount;
    context.inferenceInfo.modelName = inference_->getModel().name;
    context.inferenceInfo.parentId = 0;

    return opk::op::OpSignal::Continue;
}

} // namespace opk::stdop
