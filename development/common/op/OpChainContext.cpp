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

#include "op/OpChainContext.h"

#include <algorithm>

using namespace opk::op;

uint64_t
OpChainContext::videoFrameId(const std::string &name,
                             const open_perception_kit::metadata::ProducerInfoT &producer) {
    if (!frameResults)
        return 0;
    const auto source = videoFrames.find(name);
    if (source == videoFrames.end() || !source->second)
        return 0;
    const auto &frame = source->second;
    const auto found = videoFrameIds.find(frame);
    if (found != videoFrameIds.end())
        return found->second;
    const auto id = appendVideoSource(*frameResults,
                                      inferenceInfo.inferElementId,
                                      producer,
                                      frame->width(),
                                      frame->height(),
                                      frame->timestampNs());
    videoFrameIds.emplace(frame, id);
    return id;
}

uint64_t
OpChainContext::appendVideoSource(open_perception_kit::FrameResults &results,
                                  const std::string &inferId,
                                  const open_perception_kit::metadata::ProducerInfoT &producer,
                                  const uint32_t width,
                                  const uint32_t height,
                                  const uint64_t timestampNs) {
    open_perception_kit::metadata::FrameContextT payload;
    const auto layerId = "rootLayer_" + inferId;
    payload.layer =
        open_perception_kit::makeLayerInfo({.inferElementId = layerId, .producer = &producer});
    payload.video = std::make_unique<open_perception_kit::metadata::VideoFrameContextT>();
    payload.video->object = open_perception_kit::makeObjectMeta();
    payload.video->original_width = width;
    payload.video->original_height = height;
    if (timestampNs != opk::mediaio::InvalidTimestampNs)
        payload.video->presentation_ts_ns = timestampNs;
    const auto id = payload.video->object->id;
    results.add(std::move(payload));
    return id;
}

const opk::mediaio::VideoFrame *OpChainContext::getReadableVideoFrame(const std::string &name) {
    const auto found{videoFrames.find(name)};
    if (found == videoFrames.end() || !found->second) {
        return nullptr;
    }
    const auto &frame{found->second};
    const auto readable{[](const opk::mediaio::VideoFrame &candidate) {
        const auto planes{candidate.planes()};
        return !planes.empty() && std::ranges::all_of(planes, [](const auto &plane) {
            return plane.hasHostData() && plane.canRead();
        });
    }};
    if (readable(*frame)) {
        return frame.get();
    }
    auto &mapped{readableVideoFrames[frame]};
    if (!mapped) {
        mapped = frame->map(opk::AccessMode::Read);
    }
    return mapped && readable(*mapped) ? mapped.get() : nullptr;
}

void opk::op::OpChainContext::retainSelectedImageCrops(const std::vector<bool> &detectionKeepMask) {
    size_t next = 0;
    for (size_t index = 0; index < detectionKeepMask.size(); ++index) {
        if (detectionKeepMask[index]) {
            // copy the kept element image crop and Id to the next "free" position
            // It overrides older or same elements which has already been processed.
            inferenceImageCrops[next] = inferenceImageCrops[index];
            inferenceImageCropIds[next] = inferenceImageCropIds[index];
            // increment next counter
            ++next;
        }
    }
    // Resize arra to the number of the kept elements.
    inferenceImageCrops.resize(next);
    inferenceImageCropIds.resize(next);
}
