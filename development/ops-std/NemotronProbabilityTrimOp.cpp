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

#include "NemotronProbabilityTrimOp.h"
#include "Log.h"

namespace opk::stdop {

opk::Result<void> NemotronProbabilityTrimOp::configure(const opk::AttributeMap &attributes) {
    cacheUpdate_ = nullptr;
    log_ = false;
    for (const auto &[key, value] : attributes.raw())
        if (key != "log" || !value.isBool())
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "NemotronProbabilityTrim accepts only boolean log"));
    log_ = attributes.getBoolOrDefault("log", false);
    return {};
}

opk::Result<void> NemotronProbabilityTrimOp::bind(const size_t index,
                                                 const std::vector<opk::op::Op *> &ops) {
    cacheUpdate_ = nullptr;
    if (index == 0 || index >= ops.size() || !ops[index - 1] ||
        !(cacheUpdate_ = ops[index - 1]->as<NemotronCacheUpdateOp>()))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Probability trimming must follow NemotronCacheUpdate"));
    return {};
}

opk::Result<opk::op::OpSignal> NemotronProbabilityTrimOp::process(opk::op::OpChainContext &context) {
    if (!cacheUpdate_ || !cacheUpdate_->hasCompletedStep() || context.inferenceOutputTensorCount != 3)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Probability trimming requires an updated diar_step result"));
    const auto &step = *cacheUpdate_->preparedStep();
    const auto &tensor = context.inferenceOutputTensors[1];
    const auto shape = tensor.getShape();
    const size_t expectedFrames = (step.cachedFrames + step.inputEmbeddingFrames) * 8;
    if (tensor.getValueType() != opk::Dtype::Float32 || shape.rank != 3 ||
        shape.dims[0] != 1 || shape.dims[1] != static_cast<int>(expectedFrames) || shape.dims[2] != 8 ||
        !tensor.isValid() || context.audioFrontendFrameCount != step.validFeatureFrames)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Expected complete Float32 diar_step probabilities [1, frames, 8]"));

    const size_t offsetBytes = step.cachedFrames * 8 * 8 * sizeof(float);
    const size_t validBytes = step.validFeatureFrames * 8 * sizeof(float);
    context.inferenceOutputTensors[1] = opk::TensorView(
        tensor.getData() + offsetBytes, validBytes,
        opk::Shape(1, static_cast<int>(step.validFeatureFrames), 8),
        tensor.getValueType(), tensor.getScale(), tensor.getZeroPoint());
    if (log_)
        logSpeakers(context);
    return opk::op::OpSignal::Continue;
}

void NemotronProbabilityTrimOp::logSpeakers(const opk::op::OpChainContext &context) const {
    const auto &probabilities = context.inferenceOutputTensors[1];
    const size_t frames = static_cast<size_t>(probabilities.getShape().dims[1]);
    // Bounds use the normalized 16 kHz stream, not wall-clock processing time.
    const double origin = static_cast<double>(context.inferenceInfo.audio.windowStartSample) / 16000.0;
    bool logged = false;
    for (size_t speaker = 0; speaker < 8; ++speaker) {
        std::optional<size_t> start;
        for (size_t frame = 0; frame <= frames; ++frame) {
            const bool active = frame < frames && probabilities.get(frame * 8 + speaker) > 0.5f;
            if (active && !start)
                start = frame;
            if (!active && start) {
                opk::log::info("Speaker [{}]: {:.3f} {:.3f} speaker_{}\n",
                               context.inferenceInfo.modelName, origin + *start * 0.01,
                               origin + frame * 0.01, speaker);
                logged = true;
                start.reset();
            }
        }
    }
    // Drain the asynchronous logger and flush its targets once per reported chunk.
    if (logged)
        opk::log::flush();
}

} // namespace opk::stdop
