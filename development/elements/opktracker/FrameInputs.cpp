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
#include <map>
#include <string_view>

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

namespace {

struct ProducerObjectIds {
    std::set<uint64_t> m_seen;
    std::set<uint64_t> m_duplicates;
    std::set<uint64_t> m_previouslyFiltered;
};

using BoxDetection = open_perception_kit::metadata::BoxDetectionT;

struct TrackingCandidate {
    const BoxDetection &m_detection;
    std::array<double, 4> m_coordinates;

    BoxDetection copyToTrackingSpace(
        std::unique_ptr<open_perception_kit::metadata::ImageSpaceT> &imageSpace) const {
        const auto &space = *m_detection.box->space;
        if (!imageSpace) {
            imageSpace = std::make_unique<open_perception_kit::metadata::ImageSpaceT>(space);
            imageSpace->origin_x = 0;
            imageSpace->origin_y = 0;
            imageSpace->extent_width = space.width;
            imageSpace->extent_height = space.height;
        }
        const double scaleX = static_cast<double>(imageSpace->width) / space.width;
        const double scaleY = static_cast<double>(imageSpace->height) / space.height;
        auto copy = m_detection;
        copy.box->x = static_cast<float>(m_coordinates[0] * scaleX);
        copy.box->y = static_cast<float>(m_coordinates[1] * scaleY);
        copy.box->width = static_cast<float>(m_coordinates[2] * scaleX);
        copy.box->height = static_cast<float>(m_coordinates[3] * scaleY);
        copy.box->units = open_perception_kit::metadata::CoordinateUnits::Pixels;
        *copy.box->space = *imageSpace;
        return copy;
    }
};

std::optional<TrackingCandidate> prepareDetectionForTracking(const BoxDetection *detection,
                                                             const ProducerObjectIds &objectIds,
                                                             const bool requireObjectId) {
    if (!detection || !detection->object || !detection->box || !detection->box->space)
        return std::nullopt;
    const auto objectId = detection->object->id;
    if (objectIds.m_previouslyFiltered.contains(objectId) ||
        objectIds.m_duplicates.contains(objectId) || (requireObjectId && !objectId)) {
        return std::nullopt;
    }
    const auto &space = *detection->box->space;
    const auto projected =
        open_perception_kit::projectBoundingBox(*detection->box, space.width, space.height);
    if (!projected)
        return std::nullopt;
    return TrackingCandidate{*detection, *projected};
}

} // namespace

opk::Result<std::vector<BoxDetection>>
collectDetections(open_perception_kit::FrameResults &frameResults,
                  const Config &config,
                  std::unique_ptr<open_perception_kit::metadata::ImageSpaceT> &imageSpace,
                  const opk::DetectionFilter &activeFilter) {
    std::vector<open_perception_kit::metadata::BoxDetectionT> detections;

    if (config.inputProducers.empty())
        return detections;
    std::map<std::string_view, ProducerObjectIds> objectIdsByProducer;
    for (const auto &source : config.inputProducers) {
        objectIdsByProducer.try_emplace(source);
    }
    static const auto boxPayloadType =
        opk::outputCapability<open_perception_kit::metadata::BoxDetectionsT>().payloadType;
    // For each tracker input producer, collect the box IDs already filtered out in this frame.
    frameResults.for_each<open_perception_kit::metadata::FilteredDetectionsT>(
        [&](const auto &record) {
            const auto producer = objectIdsByProducer.find(record.source_producer);
            if (producer != objectIdsByProducer.end() &&
                record.source_payload_type == boxPayloadType) {
                producer->second.m_previouslyFiltered.insert(record.filtered_object_ids.begin(),
                                                             record.filtered_object_ids.end());
            }
        });

    std::vector<const open_perception_kit::metadata::BoxDetectionsT *> inputLayers;
    // Keep box layers from configured producers in frame order and record duplicate IDs from each
    // producer.
    frameResults.for_each<open_perception_kit::metadata::BoxDetectionsT>([&](const auto &payload) {
        if (!payload.layer || !payload.layer->producer)
            return;
        const auto producer = objectIdsByProducer.find(payload.layer->producer->instance_id);
        if (producer == objectIdsByProducer.end())
            return;
        auto &ids = producer->second;
        open_perception_kit::collectDuplicateBoxObjectIds(payload, ids.m_seen, ids.m_duplicates);
        inputLayers.push_back(&payload);
    });
    // A later layer can make an earlier detection ambiguous. Project only after checking them all.
    std::vector<TrackingCandidate> trackingCandidates;
    std::vector<opk::DetectionInfo> detectionsInFilteringScope;
    for (const auto *layer : inputLayers) {
        const auto &source = layer->layer->producer->instance_id;
        const auto &objectIds = objectIdsByProducer.at(source);
        for (const auto &detection : layer->detections) {
            const auto trackingCandidate = prepareDetectionForTracking(
                detection.get(), objectIds, static_cast<bool>(activeFilter.filter));
            if (!trackingCandidate)
                continue;
            if (activeFilter.filter) {
                detectionsInFilteringScope.emplace_back(source, detection->object->id);
                trackingCandidates.push_back(*trackingCandidate);
            } else {
                detections.push_back(trackingCandidate->copyToTrackingSpace(imageSpace));
            }
        }
    }
    if (!detectionsInFilteringScope.empty()) {
        const auto selection =
            opk::filterDetections(frameResults,
                                  detectionsInFilteringScope,
                                  activeFilter,
                                  config.inferId + "/" + config.producerInstanceId + "/input");
        if (!selection)
            return tl::unexpected(selection.error());
        for (size_t i = 0; i < trackingCandidates.size(); ++i) {
            if ((*selection)[i])
                detections.push_back(trackingCandidates[i].copyToTrackingSpace(imageSpace));
        }
    }
    return detections;
}

} // namespace opk::tracker::frameinputs
