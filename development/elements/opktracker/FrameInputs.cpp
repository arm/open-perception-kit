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

#include "FrameInputs.h"

#include "opk/Embedding.h"
#include "opk/OutputCapability.h"
#include <algorithm>

namespace opk::tracker::frameinputs {

EmbeddingBatch collectEmbeddings(const open_perception_kit::FrameResults &frameResults,
                                 const Config &config) {
    EmbeddingBatch embeddings;

    if (!config.useEmbeddings || config.embeddingProducerId.empty()) {
        return embeddings;
    }

    frameResults.for_each<open_perception_kit::metadata::ObjectEmbeddingsT>(
        [&embeddings, &config](const auto &payload) {
            if (!payload.layer || !payload.layer->producer ||
                payload.layer->producer->instance_id != config.embeddingProducerId) {
                return;
            }

            for (const auto &embedding : payload.embeddings) {
                if (!embedding || !embedding->subject_id || *embedding->subject_id == 0) {
                    continue;
                }
                if (!config.embeddingSpaceId.empty() &&
                    (!embedding->space || embedding->space->id != config.embeddingSpaceId))
                    continue;
                // Count before vector validation: a duplicate invalid candidate is still ambiguous.
                const auto [entry, inserted] =
                    embeddings.emplace(*embedding->subject_id, embedding.get());
                if (!inserted)
                    entry->second = nullptr;
            }
        });

    for (auto &[subject, embedding] : embeddings) {
        const auto *box = open_perception_kit::findSubjectBox(frameResults, subject);
        if (!embedding || !opk::embedding::valid(*embedding) || !box || !box->space ||
            !open_perception_kit::projectBoundingBox(*box, box->space->width, box->space->height))
            embedding = nullptr;
    }
    return embeddings;
}

std::vector<open_perception_kit::metadata::BoxDetectionT>
collectDetections(const open_perception_kit::FrameResults &frameResults,
                  const Config &config,
                  std::unique_ptr<open_perception_kit::metadata::ImageSpaceT> &imageSpace,
                  std::vector<opk::DetectionInfo> *detectionsInFilteringScope) {
    std::vector<open_perception_kit::metadata::BoxDetectionT> detections;

    std::map<std::string, std::set<uint64_t>> previouslyFilteredIdsByProducer;
    if (frameResults.count<open_perception_kit::metadata::FilteredDetectionsT>()) {
        const auto inputPayloadType =
            opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType;
        for (const auto &source : config.inputProducers)
            previouslyFilteredIdsByProducer.emplace(
                source, opk::previouslyFilteredObjectIds(frameResults, source, inputPayloadType));
    }
    std::map<std::string, std::set<uint64_t>> duplicateObjectIdsByProducer;
    for (const auto &source : config.inputProducers)
        duplicateObjectIdsByProducer.emplace(
            source, open_perception_kit::duplicateObjectIds(frameResults, source));
    frameResults.for_each<open_perception_kit::metadata::BoxDetectionsT>(
        [&detections,
         &config,
         &imageSpace,
         &duplicateObjectIdsByProducer,
         &previouslyFilteredIdsByProducer,
         detectionsInFilteringScope](const auto &payload) {
            if (!payload.layer || !payload.layer->producer ||
                std::ranges::find(config.inputProducers, payload.layer->producer->instance_id) ==
                    config.inputProducers.end()) {
                return;
            }

            const auto &source = payload.layer->producer->instance_id;
            const auto previouslyFilteredIds = previouslyFilteredIdsByProducer.find(source);
            for (const auto &detection : payload.detections) {
                if (!detection || !detection->object || !detection->box || !detection->box->space)
                    continue;
                if ((previouslyFilteredIds != previouslyFilteredIdsByProducer.end() &&
                     previouslyFilteredIds->second.contains(detection->object->id)) ||
                    (detectionsInFilteringScope && !detection->object->id) ||
                    duplicateObjectIdsByProducer.at(source).contains(detection->object->id))
                    continue;
                const auto &space = *detection->box->space;
                const auto projected = open_perception_kit::projectBoundingBox(
                    *detection->box,
                    imageSpace ? imageSpace->width : space.width,
                    imageSpace ? imageSpace->height : space.height);
                if (!projected)
                    continue;
                if (!imageSpace) {
                    imageSpace =
                        std::make_unique<open_perception_kit::metadata::ImageSpaceT>(space);
                    imageSpace->origin_x = 0;
                    imageSpace->origin_y = 0;
                    imageSpace->extent_width = space.width;
                    imageSpace->extent_height = space.height;
                }
                auto copy = *detection;
                copy.box->x = static_cast<float>((*projected)[0]);
                copy.box->y = static_cast<float>((*projected)[1]);
                copy.box->width = static_cast<float>((*projected)[2]);
                copy.box->height = static_cast<float>((*projected)[3]);
                copy.box->units = open_perception_kit::metadata::CoordinateUnits::Pixels;
                *copy.box->space = *imageSpace;
                if (detectionsInFilteringScope)
                    detectionsInFilteringScope->emplace_back(source, copy.object->id);
                detections.push_back(std::move(copy));
            }
        });

    return detections;
}

} // namespace opk::tracker::frameinputs
