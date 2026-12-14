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

#include "AudioFrameTrimOp.h"

#include "op/OpChainContext.h"

namespace opk::stdop {

opk::Result<void> AudioFrameTrimOp::configure(const opk::AttributeMap &attributes) {
    for (const auto &[key, value] : attributes.raw()) {
        if (key != "outputTensorIndex" || !value.isInt())
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                            "AudioFrameTrim accepts only an integer outputTensorIndex"));
    }

    const auto index = attributes.getIntOrDefault("outputTensorIndex", 0);
    if (index < 0 || index >= static_cast<int64_t>(opk::MaxTensorCount))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                        "Invalid AudioFrameTrim output tensor index"));

    outputTensorIndex_ = static_cast<size_t>(index);

    return {};
}

opk::Result<void> AudioFrameTrimOp::bind(const size_t index, const std::vector<opk::op::Op *> &ops) {
    return {};
}

opk::Result<opk::op::OpSignal> AudioFrameTrimOp::process(opk::op::OpChainContext &context) {
    if (outputTensorIndex_ >= context.inferenceOutputTensorCount)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "AudioFrameTrim output tensor is missing"));

    auto &tensor = context.inferenceOutputTensors[outputTensorIndex_];
    auto shape = tensor.getShape();
    if (tensor.getValueType() != opk::Dtype::Float32 || shape.rank != 3 ||
        shape.dims[0] != 1 || shape.dims[1] <= 0 || shape.dims[2] <= 0 || !tensor.isValid())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "AudioFrameTrim requires Float32 [1, frames, features]"));

    const auto frames = context.audioFrontendFrameCount;
    if (!frames || *frames == 0 || *frames > static_cast<size_t>(shape.dims[1]))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "AudioFrameTrim requires a valid frontend frame count"));

    shape.dims[1] = static_cast<int>(*frames);
    const size_t byteCount = shape.getFullValueCount() * sizeof(float);
    tensor = opk::TensorView(tensor.getData(), byteCount, shape, tensor.getValueType(),
                             tensor.getScale(), tensor.getZeroPoint());
    return opk::op::OpSignal::Continue;
}

} // namespace opk::stdop
