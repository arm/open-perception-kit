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

#include "NemotronCacheUpdateOp.h"
#include "NemotronFeaturePreprocessOp.h"

#include <climits>
#include <cmath>
#include <cstdint>

namespace opk::stdop {
namespace {
opk::Result<std::span<const float>> outputRows(const opk::TensorView &tensor, const size_t rows,
                                                const int columns) {
    const auto shape = tensor.getShape();
    if (shape.rank != 3 || shape.dims[0] != 1 || shape.dims[1] != static_cast<int>(rows) ||
        shape.dims[2] != columns || tensor.getValueType() != opk::Dtype::Float32 || !tensor.isValid() ||
        reinterpret_cast<std::uintptr_t>(tensor.getData()) % alignof(float) != 0)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid diar_step cache-update output"));
    return std::span<const float>(reinterpret_cast<const float *>(tensor.getData()), rows * columns);
}
}

opk::Result<void> NemotronCacheUpdateOp::configure(const opk::AttributeMap &attributes) {
    configured_ = false;
    inference_ = nullptr;
    resizable_ = nullptr;
    shared_ = nullptr;
    resetCache();
    config_ = {0, 0, 0};
    for (const auto &[key, value] : attributes.raw()) {
        if (key == "silenceEmbedding") {
            if (!value.isArray() || value.asArray().size() != silence_.size())
                return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Expected 512-value silenceEmbedding"));
            for (size_t i = 0; i < silence_.size(); ++i) {
                const auto &entry = value.asArray()[i];
                if (!entry.isInt() && !entry.isDouble())
                    return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Silence embedding must be numeric"));
                silence_[i] = static_cast<float>(entry.asDouble());
                if (!std::isfinite(silence_[i]))
                    return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Silence embedding must be finite"));
            }
        } else if (key == "fifoLength" || key == "updatePeriod" || key == "speakerCacheLength") {
            if (!value.isInt() || value.asInt() < 0 || value.asInt() > INT_MAX / 16)
                return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Invalid cache length"));
            const auto count = static_cast<size_t>(value.asInt());
            if (key == "fifoLength") config_.fifoLength = count;
            else if (key == "updatePeriod") config_.updatePeriod = count;
            else config_.speakerCacheLength = count;
        } else {
            if (!value.isInt() && !value.isDouble())
                return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Invalid cache score parameter"));
            const auto number = static_cast<float>(value.asDouble());
            if (key == "predictionThreshold") config_.predictionThreshold = number;
            else if (key == "latestFramesBoost") config_.latestFramesBoost = number;
            else if (key == "strongBoostRate") config_.strongBoostRate = number;
            else if (key == "weakBoostRate") config_.weakBoostRate = number;
            else if (key == "minPositiveRate") config_.minPositiveRate = number;
            else return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Unknown NemotronCacheUpdate attribute"));
        }
    }
    if (!attributes.contains("fifoLength") || !attributes.contains("updatePeriod") || !attributes.contains("silenceEmbedding"))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Specify fifoLength, updatePeriod and silenceEmbedding"));
    configured_ = true; // Remaining numerical constraints are checked by cache_.configure() at bind.
    return {};
}

opk::Result<void> NemotronCacheUpdateOp::bind(const size_t index, const std::vector<opk::op::Op *> &ops) {
    inference_ = nullptr;
    resizable_ = nullptr;
    shared_ = nullptr;
    resetCache();
    if (!configured_ || index < 2 || index >= ops.size() || !ops[index - 2] || !ops[index - 1])
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Cache update requires feature preparation and inference"));
    const auto *const features = ops[index - 2]->as<NemotronFeaturePreprocessOp>();
    const auto *const inference = ops[index - 1]->as<opk::op::OpInterfaceInference>();
    auto *const resizable = ops[index - 1]->as<opk::op::OpInterfaceResizableInput>();
    if (!features || !inference || !resizable || inference->getModel().inputs.size() != 2)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Expected FeaturePreprocess, diar_step, CacheUpdate"));
    const auto &input = inference->getModel().inputs[1];
    if (input.dataKind != opk::DataKind::RawTensorData || input.valueType != opk::Dtype::Float32 ||
        input.shape.rank != 3 || input.shape.dims[0] != 1 || input.shape.dims[2] != 512 ||
        input.matchShapeOutputIndex != opk::InvalidTensorIndex)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Cache input must be raw Float32 [1, frames, 512]"));
    for (const auto &feedback : inference->getModel().tensorFeedbacks)
        if (feedback.toInputTensorIndex == 1)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Cache input cannot also use tensor feedback"));
    config_.maxChunkFrames = features->maxChunkEmbeddingFrames();
    if (const auto result = cache_.configure(config_, silence_); !result)
        return result;
    inference_ = inference;
    resizable_ = resizable;
    shared_ = ops[index - 1]->as<opk::op::OpInterfaceSharedInput>();
    return {};
}

void NemotronCacheUpdateOp::resetCache() {
    cache_.reset();
    step_.reset();
    pending_ = false;
}

opk::Result<void> NemotronCacheUpdateOp::prepareInput(const preproc::NemotronFeatureBuffer::Window &window) {
    if (!inference_ || pending_)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cache is unbound or previous inference was not updated"));
    const size_t cached = cache_.cachedFrames();
    const size_t inputFrames = window.paddedFrameCount / 8;
    if (window.validFrameCount == 0 || window.paddedFrameCount % 8 != 0 ||
        window.validFrameCount > window.paddedFrameCount || (window.validFrameCount + 7) / 8 > config_.maxChunkFrames ||
        cached + inputFrames > INT_MAX / 8)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid prepared diarization window"));
    if (const auto result = resizable_->resizeInputTensor(1, opk::Shape(1, static_cast<int>(cached), 512)); !result)
        return result;
    if (shared_) {
        if (const auto result = shared_->setOwnedInputStorage(1); !result)
            return result;
    }
    // Empty cache is a genuine zero-row tensor; its data pointer need not be non-null.
    if (cached) {
        auto *const data = inference_->getTensorDataAddress(1);
        if (!data || reinterpret_cast<std::uintptr_t>(data) % alignof(float) != 0)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cache input must be writable and Float32-aligned"));
        if (const auto result = cache_.copyTo({reinterpret_cast<float *>(data), cached * 512}); !result)
            return result;
    }
    step_ = Step{cached, window.validFrameCount, inputFrames};
    pending_ = true;
    return {};
}

opk::Result<opk::op::OpSignal> NemotronCacheUpdateOp::process(opk::op::OpChainContext &context) {
    if (!inference_ || !pending_ || !step_ || context.inferenceOutputTensorCount != 3)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cache update requires one prepared diar_step result"));
    const auto embeddings = outputRows(context.inferenceOutputTensors[0], step_->inputEmbeddingFrames, 512);
    if (!embeddings) return tl::unexpected(embeddings.error());
    const auto probabilities = outputRows(context.inferenceOutputTensors[2], step_->cachedFrames + step_->inputEmbeddingFrames, 8);
    if (!probabilities) return tl::unexpected(probabilities.error());
    const size_t currentFrames = (step_->validFeatureFrames + 7) / 8;
    if (const auto result = cache_.update(embeddings->first(currentFrames * 512), *probabilities); !result)
        return tl::unexpected(result.error());
    pending_ = false;
    return opk::op::OpSignal::Continue;
}

} // namespace opk::stdop
