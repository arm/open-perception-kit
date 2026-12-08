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

#include "InferenceControllerOp.h"

#include <algorithm>
#include <fmt/core.h>
#include <map>
#include <memory>
#include <utility>

#include "opk/FrameResults.h"
#include "opk/InferenceRegion.h"
#include "opk/Result.h"
#include "opk/Types.h"
#include "tl/expected.hpp"

using namespace opk::stdop;

InferenceControllerOp::InferenceControllerOp() = default;
InferenceControllerOp::~InferenceControllerOp() = default;

opk::Result<void> InferenceControllerOp::bind(size_t index, const std::vector<opk::op::Op *> &ops) {
    return {};
}

opk::Result<void> InferenceControllerOp::configure(const opk::AttributeMap &attributes) {
    for (const auto &[key, value] : attributes.raw()) {
        if (key != "sourceOp" && key != "sourceProducer" && key != "requirePrompt") {
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                            "Unknown InferenceController attribute: " + key));
        }
    }
    if (attributes.contains("sourceOp") && attributes.contains("sourceProducer"))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                        "Choose sourceOp or sourceProducer, not both"));
    if (attributes.contains("requirePrompt") && !attributes.at("requirePrompt").isBool()) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "requirePrompt must be boolean"));
    }
    requirePrompt = attributes.getBoolOrDefault("requirePrompt", false);
    useBoxes = attributes.contains("sourceOp") || attributes.contains("sourceProducer");
    input = {"input",
             opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType,
             attributes.getStringOrDefault("sourceProducer", ""),
             attributes.getStringOrDefault("sourceOp", "")};
    if (attributes.contains("sourceOp") && input.sourceOp.empty())
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "sourceOp must name a concrete operation"));
    return {};
}

std::vector<opk::InputReference> InferenceControllerOp::getRequiredInputs() const {
    return useBoxes ? std::vector<opk::InputReference>{input} : std::vector<opk::InputReference>{};
}

opk::Result<opk::op::OpSignal>
InferenceControllerOp::process(opk::op::OpChainContext &opChainContext) {
    // Idle prompt-only chains must skip image conversion as well as inference.
    if (requirePrompt && (!opChainContext.prompt || !opChainContext.prompt->payload)) {
        return opk::op::OpSignal::SkipStage;
    }
    auto *pipelineVideoFrame = opChainContext.getVideoFrame("pipelineVideoFrame");

    // TODO: later it can be also audio data not video only
    if (pipelineVideoFrame == nullptr) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                      "InferenceControllerOp needs pipelineVideoFrame VideoFrame"));
    }

    opChainContext.inferenceInfo.modelName.clear();
    opChainContext.inferenceImageCrops.clear();
    opChainContext.inferenceImageCropIds.clear();
    const auto region = opChainContext.inferenceRegion.value_or(
        opk::PixelRect{0, 0, pipelineVideoFrame->width(), pipelineVideoFrame->height()});
    if (region.isEmpty() ||
        !region.fitsWithin(pipelineVideoFrame->width(), pipelineVideoFrame->height()))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid execution ROI"));

    if (!useBoxes) {
        const auto producer = producerInfo(
            opChainContext.inferenceInfo.inferElementId, opName, "opk-std-ops/InferenceController");
        const auto frameId = opChainContext.videoFrameId("pipelineVideoFrame", producer);

        opChainContext.inferenceImageCrops.push_back(region);

        opChainContext.inferenceImageCropIds.push_back(frameId);
    } else {
        const auto producerId = opChainContext.inputProducerId(instanceId, input);
        std::map<uint64_t, size_t> identities;
        open_perception_kit::forEachBoxDetectionFromProducer(
            *opChainContext.frameResults, producerId, [&](const auto &item) {
                if (item.object && item.object->id != 0)
                    ++identities[item.object->id];
            });
        open_perception_kit::forEachBoxDetectionFromProducer(
            *opChainContext.frameResults,
            producerId,
            [&opChainContext, pipelineVideoFrame, &identities, &region](const auto &r) {
                if (!r.box || !r.object || r.object->id == 0 || identities[r.object->id] != 1) {
                    return;
                }

                const auto projected = open_perception_kit::projectBoundingBox(
                    *r.box, pipelineVideoFrame->width(), pipelineVideoFrame->height());
                if (!projected)
                    return;
                const auto left = std::clamp(
                    (*projected)[0], 0.0, static_cast<double>(pipelineVideoFrame->width()));
                const auto top = std::clamp(
                    (*projected)[1], 0.0, static_cast<double>(pipelineVideoFrame->height()));
                const auto right = std::clamp((*projected)[0] + (*projected)[2],
                                              left,
                                              static_cast<double>(pipelineVideoFrame->width()));
                const auto bottom = std::clamp((*projected)[1] + (*projected)[3],
                                               top,
                                               static_cast<double>(pipelineVideoFrame->height()));
                // Preserve existing truncation for valid, unclipped pixel crops.
                const auto rect =
                    opk::intersectPixelRects(opk::PixelRect{static_cast<size_t>(left),
                                                            static_cast<size_t>(top),
                                                            static_cast<size_t>(right - left),
                                                            static_cast<size_t>(bottom - top)},
                                             region);
                if (rect.isEmpty())
                    return;

                opChainContext.inferenceImageCrops.push_back(rect);
                opChainContext.inferenceImageCropIds.push_back(r.object->id);
            });
    }

    return opk::op::OpSignal::Continue;
}
