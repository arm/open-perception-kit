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

#include "MobileSamBoxInputOp.h"

#include "opk/BoxPromptInputs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace opk::stdop {

std::span<const op::PromptConsumerCapability> MobileSamBoxInputOp::promptCapabilities() const {
    static constexpr std::array capabilities{
        op::PromptConsumerCapability{BoxPromptFormat, "mobilesam-box-v1", {1}}};
    return capabilities;
}

opk::op::InferenceInputBinding MobileSamBoxInputOp::getInputBinding() const {
    return {inferenceInstanceId, inputImageSourceName, {&inputBoxTensorIndex, 1}};
}

bool MobileSamBoxInputOp::acceptsPrompt(const opk::PromptFormat format,
                                        const std::string_view inferenceInstance,
                                        const std::string_view sourceName) const {
    return format == opk::BoxPromptFormat && inference != nullptr &&
           inferenceInstanceId == inferenceInstance && inputImageSourceName == sourceName;
}

opk::Result<void> MobileSamBoxInputOp::configure(const opk::AttributeMap &attributes) {
    for (const auto &[name, value] : attributes.raw()) {
        if (name != "inferenceInstance" && name != "inputBoxTensorIndex" &&
            name != "inputImageSourceName") {
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                            "Unknown MobileSamBoxInput attribute: " + name));
        }
        if ((name == "inputBoxTensorIndex" && !value.isInt()) ||
            (name != "inputBoxTensorIndex" && !value.isString())) {
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                            "Invalid MobileSamBoxInput attribute: " + name));
        }
    }
    if (!attributes.contains("inferenceInstance") || !attributes.contains("inputBoxTensorIndex")) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidData,
                      "MobileSamBoxInput needs inferenceInstance and inputBoxTensorIndex"));
    }
    inferenceInstanceId = attributes.getString("inferenceInstance");
    inputImageSourceName =
        attributes.getStringOrDefault("inputImageSourceName", "pipelineVideoFrame");
    const auto index = attributes.getInt("inputBoxTensorIndex");
    if (index < 0 || index >= static_cast<int64_t>(opk::MaxTensorCount) ||
        inferenceInstanceId.empty() || inputImageSourceName.empty()) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidData,
                      "MobileSamBoxInput requires a valid tensor index and destination"));
    }
    inputBoxTensorIndex = static_cast<size_t>(index);
    return {};
}

opk::Result<void> MobileSamBoxInputOp::bind(const size_t index,
                                            const std::vector<opk::op::Op *> &ops) {
    inference = nullptr;
    sharedInput = nullptr;
    if (index == 0 || index >= ops.size() || ops.size() - index < 2 || loopId != 0 ||
        ops[index - 1]->loopId != 0 || ops[index + 1]->loopId != 0) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                      "MobileSamBoxInput requires an unlooped image/box/inference sequence"));
    }
    const auto *const image = ops[index - 1]->as<op::OpInterfaceImageInputPreprocessor>();
    const auto *const backend = ops[index + 1]->as<opk::op::OpInterfaceInference>();
    const auto imageBinding = image ? image->getImageInputBinding() : op::InferenceInputBinding{};
    if (!image || imageBinding.tensorIndices.size() != 1 || !backend ||
        ops[index + 1]->instanceId != inferenceInstanceId ||
        imageBinding.inferenceInstance != inferenceInstanceId ||
        imageBinding.sourceName != inputImageSourceName ||
        imageBinding.tensorIndices[0] == inputBoxTensorIndex) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                        "MobileSamBoxInput needs matching explicit image binding "
                                        "and the configured source"));
    }
    const auto &model = backend->getModel();
    if (model.inputs.size() != 2 || inputBoxTensorIndex >= model.inputs.size() ||
        imageBinding.tensorIndices[0] >= model.inputs.size()) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                      "MobileSamBoxInput requires distinct image and box inputs"));
    }
    const auto &boxInput = model.inputs[inputBoxTensorIndex];
    const auto &imageInput = model.inputs[imageBinding.tensorIndices[0]];
    if (boxInput.valueType != opk::Dtype::Float32 || !(boxInput.shape == opk::Shape(1, 1, 2, 2)) ||
        !boxInput.valueInputs.empty() ||
        boxInput.matchShapeOutputIndex != opk::InvalidTensorIndex ||
        imageInput.valueType != opk::Dtype::Float32 ||
        imageInput.dataKind != opk::DataKind::ImageRgbChw || imageInput.shape.dims[0] != 1 ||
        !imageInput.tryGetImageTensorSize(modelWidth, modelHeight) || imageInput.keepAspectRatio ||
        !imageInput.valueInputs.empty() ||
        imageInput.matchShapeOutputIndex != opk::InvalidTensorIndex ||
        !opk::MeanStd::isDefaultMean(imageInput.mean) ||
        !opk::MeanStd::isDefaultStd(imageInput.std)) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                        "MobileSamBoxInput requires the qualified Float32 "
                                        "full-image stretch and box contract"));
    }
    inference = backend;
    sharedInput = ops[index + 1]->as<opk::op::OpInterfaceSharedInput>();
    return {};
}

namespace {
// Check corners at the precision used by the bound model.
Result<std::array<float, 4>> modelCorners(const open_perception_kit::metadata::PromptBoxT &box,
                                          const size_t width,
                                          const size_t height) {
    const std::array<float, 4> corners{static_cast<float>(box.left * width),
                                       static_cast<float>(box.top * height),
                                       static_cast<float>(box.right * width),
                                       static_cast<float>(box.bottom * height)};
    if (corners[0] >= corners[2] || corners[1] >= corners[3]) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidData,
                      "MobileSamBoxInput box collapses in Float32 model coordinates"));
    }
    return corners;
}
} // namespace

Result<void> MobileSamBoxInputOp::validatePromptEdit(const PromptSnapshot &snapshot) const {
    const auto valid = validateBoxPrompt(snapshot, inferenceInstanceId, inputImageSourceName);
    if (!valid || !snapshot.payload) {
        return valid;
    }
    if (!inference) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "MobileSamBoxInput is not bound"));
    }
    const auto corners = modelCorners(
        static_cast<const BoxPromptPayload &>(*snapshot.payload).box, modelWidth, modelHeight);
    if (!corners) {
        return tl::unexpected(corners.error());
    }
    return {};
}

opk::Result<void> MobileSamBoxInputOp::writeInputs(opk::op::OpChainContext &context) {
    const auto &prompt = *context.prompt;
    const auto validation =
        opk::validateBoxPrompt(prompt, inferenceInstanceId, inputImageSourceName);
    if (!validation) {
        return tl::unexpected(validation.error());
    }
    const auto corners = modelCorners(
        static_cast<const BoxPromptPayload &>(*prompt.payload).box, modelWidth, modelHeight);
    if (!corners) {
        return tl::unexpected(corners.error());
    }
    const auto *const frame = context.getVideoFrame(inputImageSourceName);
    const auto &image = context.inferenceInfo.image;
    bool fullFrame = false;
    if (context.frameResults) {
        context.frameResults->for_each<open_perception_kit::metadata::FrameContextT>(
            [&](const auto &frameContext) {
                if (frameContext.video && frameContext.video->object &&
                    frameContext.video->object->id == context.inferenceInfo.parentId) {
                    const auto &video = *frameContext.video;
                    fullFrame = video.original_width == image.width &&
                                video.original_height == image.height && image.cropX == 0 &&
                                image.cropY == 0 && image.frameId == video.object->id &&
                                image.frameWidth == video.original_width &&
                                image.frameHeight == video.original_height;
                }
            });
    }
    if (!inference || !frame || !fullFrame || context.inferenceInfo.parentId == 0 ||
        image.width == 0 || image.height == 0 || image.width != frame->width() ||
        image.height != frame->height() || image.modelWidth != modelWidth ||
        image.modelHeight != modelHeight || image.letterboxLeft != 0 || image.letterboxRight != 0 ||
        image.letterboxTop != 0 || image.letterboxBottom != 0) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidData,
                      "MobileSamBoxInput requires the current uncropped full-image stretch"));
    }
    if (sharedInput) {
        const auto owned = sharedInput->setOwnedInputStorage(inputBoxTensorIndex);
        if (!owned) {
            return tl::unexpected(owned.error());
        }
    }
    auto *const destination = inference->getTensorDataAddress(inputBoxTensorIndex);
    if (!destination) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidData, "MobileSamBoxInput box input is not writable"));
    }
    std::memcpy(destination, corners->data(), sizeof(*corners));
    return {};
}

} // namespace opk::stdop
