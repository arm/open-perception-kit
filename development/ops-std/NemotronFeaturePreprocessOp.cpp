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

#include "NemotronFeaturePreprocessOp.h"
#include "NemotronCacheUpdateOp.h"

#include <climits>
#include <cstdint>

namespace opk::stdop {
using opk::op::OpSignal;

opk::Result<void> NemotronFeaturePreprocessOp::configure(const opk::AttributeMap &attributes) {
    configured_ = false;
    cacheUpdate_ = nullptr;
    inference_ = nullptr;
    resizable_ = nullptr;
    shared_ = nullptr;
    resetStream();
    for (const auto &[key, value] : attributes.raw()) {
        if ((key != "chunkFrames" && key != "rightContextFrames" && key != "maxInputFrames") || !value.isInt())
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Invalid Nemotron feature attributes"));
    }
    const auto chunk = attributes.getIntOrDefault("chunkFrames", -1);
    const auto right = attributes.getIntOrDefault("rightContextFrames", -1);
    const auto input = attributes.getIntOrDefault("maxInputFrames", -1);
    if (chunk <= 0 || right < 0 || input <= 0 || chunk > INT_MAX / 128 ||
        right > INT_MAX / 128 || input > INT_MAX / 128)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                        "Specify bounded chunkFrames, rightContextFrames and maxInputFrames"));
    // After draining, fewer than chunk+right frames remain. Reserve one full delivery too.
    if (const auto result = buffer_.configure({static_cast<size_t>(chunk), static_cast<size_t>(right),
                                              static_cast<size_t>(chunk + right + input)}); !result)
        return result;
    chunkFrames_ = static_cast<size_t>(chunk);
    maxInputFrames_ = static_cast<size_t>(input);
    configured_ = true;
    return {};
}

opk::Result<void> NemotronFeaturePreprocessOp::bind(const size_t index,
                                                   const std::vector<opk::op::Op *> &ops) {
    cacheUpdate_ = nullptr;
    inference_ = nullptr;
    resizable_ = nullptr;
    shared_ = nullptr;
    resetStream();
    if (!configured_ || index >= ops.size() || index + 1 >= ops.size() || !ops[index + 1])
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Feature preparation must precede inference"));
    auto *const next = ops[index + 1];
    const auto *const inference = next->as<opk::op::OpInterfaceInference>();
    auto *const resizable = next->as<opk::op::OpInterfaceResizableInput>();
    if (!inference || !resizable || inference->getModel().inputs.empty())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Feature input requires resizable inference"));
    const auto &input = inference->getModel().inputs[0];
    if (input.dataKind != opk::DataKind::RawTensorData || input.valueType != opk::Dtype::Float32 ||
        input.shape.rank != 3 || input.shape.dims[0] != 1 || input.shape.dims[2] != 128 ||
        input.matchShapeOutputIndex != opk::InvalidTensorIndex)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Expected raw Float32 feature input [1, frames, 128]"));
    if (index + 2 < ops.size() && ops[index + 2])
        cacheUpdate_ = ops[index + 2]->as<NemotronCacheUpdateOp>();
    if (inference->getModel().inputs.size() > 1 && !cacheUpdate_)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Diarization cache input requires an adjacent NemotronCacheUpdate"));
    if (cacheUpdate_)
        cacheUpdate_->resetCache();
    inference_ = inference;
    resizable_ = resizable;
    shared_ = next->as<opk::op::OpInterfaceSharedInput>();
    return {};
}

void NemotronFeaturePreprocessOp::resetStream() {
    if (cacheUpdate_)
        cacheUpdate_->resetCache();
    buffer_.reset();
    origin_.reset();
    nextInputSample_.reset();
    timestampSample_.reset();
    timestampNs_.reset();
    prepared_.reset();
    discontinuityPending_ = true;
}

void NemotronFeaturePreprocessOp::finishInput() { buffer_.finish(); }
bool NemotronFeaturePreprocessOp::hasReadyOutput() const { return inference_ && buffer_.nextWindow().has_value(); }
const std::optional<preproc::NemotronFeatureBuffer::Window> &NemotronFeaturePreprocessOp::preparedWindow() const {
    return prepared_;
}

opk::Result<OpSignal> NemotronFeaturePreprocessOp::process(opk::op::OpChainContext &context) {
    if (!inference_ || context.inferenceOutputTensorCount == 0)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Missing bound feature input"));
    const auto &tensor = context.inferenceOutputTensors[0];
    const auto shape = tensor.getShape();
    if (shape.rank != 3 || shape.dims[0] != 1 || shape.dims[1] <= 0 || shape.dims[2] != 128 ||
        static_cast<size_t>(shape.dims[1]) > maxInputFrames_ || tensor.getValueType() != opk::Dtype::Float32 ||
        !tensor.isValid() || reinterpret_cast<std::uintptr_t>(tensor.getData()) % alignof(float) != 0 ||
        context.audioFrontendFrameCount != static_cast<size_t>(shape.dims[1]))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Expected trimmed, aligned Float32 frontend features"));
    const auto &audio = context.inferenceInfo.audio;
    const auto samples = static_cast<uint64_t>(shape.dims[1]) * 160;
    if (audio.sampleRateHz != 16000 || audio.windowStartSample > UINT64_MAX - samples ||
        audio.windowEndSample < audio.windowStartSample + samples)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid frontend audio interval"));
    if (audio.discontinuity)
        resetStream();
    if (nextInputSample_ && audio.windowStartSample != *nextInputSample_)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Frontend features must be contiguous; reset at gaps"));
    if (const auto result = buffer_.append({reinterpret_cast<const float *>(tensor.getData()),
                                          static_cast<size_t>(shape.dims[1]) * 128}); !result)
        return tl::unexpected(result.error());
    if (!origin_)
        origin_ = context.inferenceInfo;
    if (!timestampNs_ && audio.windowStartTimestampNs) {
        timestampSample_ = audio.windowStartSample;
        timestampNs_ = audio.windowStartTimestampNs;
    }
    nextInputSample_ = audio.windowStartSample + samples;
    return OpSignal::Continue;
}

std::optional<uint64_t> NemotronFeaturePreprocessOp::timestamp(const uint64_t sample) const {
    if (!timestampNs_)
        return std::nullopt;
    const bool later = sample >= *timestampSample_;
    const auto distance = later ? sample - *timestampSample_ : *timestampSample_ - sample;
    if (distance > UINT64_MAX / 62500)
        return std::nullopt;
    const auto offset = distance * 62500;
    if (later)
        return offset <= UINT64_MAX - *timestampNs_ ? std::optional<uint64_t>(*timestampNs_ + offset) : std::nullopt;
    return offset <= *timestampNs_ ? std::optional<uint64_t>(*timestampNs_ - offset) : std::nullopt;
}

opk::Result<OpSignal> NemotronFeaturePreprocessOp::drainOutput(opk::op::OpChainContext &context) {
    const auto window = buffer_.nextWindow();
    if (!inference_ || !window || !origin_)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "No feature window is ready"));
    if (const auto result = resizable_->resizeInputTensor(0, opk::Shape(1, static_cast<int>(window->paddedFrameCount), 128)); !result)
        return tl::unexpected(result.error());
    if (shared_) {
        if (const auto result = shared_->setOwnedInputStorage(0); !result)
            return tl::unexpected(result.error());
    }
    // Resizing or ownership changes may invalidate the old pointer. Query only afterward.
    auto *const data = inference_->getTensorDataAddress(0);
    if (!data || reinterpret_cast<std::uintptr_t>(data) % alignof(float) != 0)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Feature input must be writable and Float32-aligned"));
    if (cacheUpdate_) {
        if (const auto result = cacheUpdate_->prepareInput(*window); !result)
            return tl::unexpected(result.error());
    }
    const auto prepared = buffer_.prepare({reinterpret_cast<float *>(data), window->paddedFrameCount * 128});
    if (!prepared)
        return tl::unexpected(prepared.error());
    prepared_ = *prepared;
    context.inferenceInfo = *origin_;
    context.inferenceInfo.modelName = inference_->getModel().name;
    context.inferenceInfo.parentId = 0;
    auto &audio = context.inferenceInfo.audio;
    audio.windowStartSample = origin_->audio.windowStartSample + prepared->startFrame * 160;
    audio.windowEndSample = audio.windowStartSample + prepared->validFrameCount * 160;
    audio.windowStartTimestampNs = timestamp(audio.windowStartSample);
    audio.windowEndTimestampNs = timestamp(audio.windowEndSample);
    audio.hopSampleCount = chunkFrames_ * 160;
    audio.discontinuity = discontinuityPending_;
    audio.pcmRms.reset();
    discontinuityPending_ = false;
    context.audioFrontendFrameCount = prepared->validFrameCount;
    context.inferenceOutputTensorCount = 0;
    return OpSignal::Continue;
}

} // namespace opk::stdop
