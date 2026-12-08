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
        if (key != "sourceOp" && key != "sourceProducer" && key != "requirePrompt" &&
            key != "filter") {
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
    const bool hasBoxInput =
        attributes.contains("sourceOp") || attributes.contains("sourceProducer");
    opk::InputReference configuredInput{
        "input",
        opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType,
        attributes.getStringOrDefault("sourceProducer", ""),
        attributes.getStringOrDefault("sourceOp", "")};
    if (attributes.contains("sourceOp") && configuredInput.sourceOp.empty())
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "sourceOp must name a concrete operation"));
    opk::DetectionFilter startupFilter;
    if (attributes.contains("filter")) {
        const auto filter = attributes.getObjectOrNull("filter");
        if (!hasBoxInput || !filter || !filter->contains("script"))
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                            "A filter requires a box input and script"));
        const auto parameters = filter->getObjectOrNull("params");
        if (filter->contains("params") && !parameters)
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Filter params must be an object"));
        auto loaded = opk::loadDetectionFilter(
            filter->getString("script"), parameters ? nlohmann::json(*parameters).dump() : "{}");
        if (!loaded)
            return tl::unexpected(loaded.error());
        startupFilter = std::move(*loaded);
    }
    input = std::move(configuredInput);
    requirePrompt = attributes.getBoolOrDefault("requirePrompt", false);
    useBoxes = hasBoxInput;
    configuredFilter = std::move(startupFilter);
    return {};
}

std::vector<opk::InputReference> InferenceControllerOp::getRequiredInputs() const {
    return useBoxes ? std::vector<opk::InputReference>{input} : std::vector<opk::InputReference>{};
}

std::vector<opk::OutputCapability> InferenceControllerOp::getProvidedOutputs() const {
    if (useBoxes)
        return {opk::outputCapability<open_perception_kit::metadata::FilteredDetectionsT>()};
    return {};
}

bool InferenceControllerOp::supportsDetectionFilter() const {
    return useBoxes;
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
        const auto previouslyFilteredObjectIds = opk::previouslyFilteredObjectIds(
            *opChainContext.frameResults, producerId, input.payloadType);
        const auto duplicateObjectIds = open_perception_kit::findDuplicateObjectIdsFromProducer(
            *opChainContext.frameResults, producerId);
        open_perception_kit::forEachBoxDetectionFromProducer(
            *opChainContext.frameResults,
            producerId,
            [&opChainContext,
             pipelineVideoFrame,
             &duplicateObjectIds,
             &region,
             &previouslyFilteredObjectIds](const auto &r) {
                if (!r.box || !r.object || r.object->id == 0 ||
                    duplicateObjectIds.contains(r.object->id) ||
                    previouslyFilteredObjectIds.contains(r.object->id)) {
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
        if (auto result = filterCrops(opChainContext, producerId); !result)
            return tl::unexpected(result.error());
    }

    return opk::op::OpSignal::Continue;
}

opk::Result<void> InferenceControllerOp::filterCrops(opk::op::OpChainContext &context,
                                                     const std::string &producerId) const {
    const auto *activeFilter = &configuredFilter;
    const bool filterSetAtRuntime =
        context.runtimeFilterUpdates && context.runtimeFilterUpdates->contains(instanceId);
    if (filterSetAtRuntime) {
        activeFilter = &context.runtimeFilterUpdates->at(instanceId);
    }
    if (activeFilter->filter && !context.inferenceImageCropIds.empty()) {
        std::vector<opk::DetectionInfo> detectionsInFilteringScope;
        detectionsInFilteringScope.reserve(context.inferenceImageCropIds.size());
        for (const auto id : context.inferenceImageCropIds) {
            detectionsInFilteringScope.emplace_back(producerId, id);
        }
        const auto filteringMemberId =
            opk::producerInstanceId(context.inferenceInfo.inferElementId, instanceId);
        const auto detectionKeepMask = opk::filterDetections(
            *context.frameResults, detectionsInFilteringScope, *activeFilter, filteringMemberId);
        if (!detectionKeepMask)
            return tl::unexpected(detectionKeepMask.error());
        context.retainSelectedImageCrops(*detectionKeepMask);
    }
    return {};
}
