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

#pragma once

#include "opk/DetectionFilter.h"
#include "opk/OutputCapability.h"

#include "mediaio/VideoFrame.h"
#include "opk/FrameResults.h"
#include "opk/PcmRingBuffer.h"
#include "opk/PromptInputs.h"
#include "opk/TensorView.h"
#include "opk/Types.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace opk::op {

/**
 * @brief Execution context passed to each operation in an OpChain.
 *
 * OpChainContext carries the mutable data shared across operations during execution.
 * It contains named video frames for inter-operation media flow, inference tensor information,
 * and the final FrameResults output structure. Scheduler control is handled by OpChain and
 * process() return signals rather than by mutable context flags.
 */
struct OpChainContext {

    opk::FiltersSnapshot runtimeFilterUpdates;

    /// Per-frame snapshot of explicit external input connections.
    opk::InputBindingSnapshot inputBindings;

    /// Immutable selection for this execution; absent for direct-runtime full-frame callers.
    std::optional<opk::PixelRect> inferenceRegion;
    /// Set by the scheduler for an affected inference Op; acknowledged only after reset succeeds.
    bool imageFeedbackResetPending = false;
    /// Per-Op invocation snapshot; the scheduler acknowledges only successful process calls.
    bool inputsInvalidated = false;

    std::string inputProducerId(const std::string_view consumerId,
                                const opk::InputReference &input) const {
        return opk::resolveInputProducerId(input,
                                           consumerId,
                                           inferenceInfo.inferElementId,
                                           opk::inputBindingValues(inputBindings));
    }
    /// Optional immutable prompt pinned to this invocation; no GStreamer dependency.
    std::shared_ptr<const opk::PromptSnapshot> prompt;

    /// Prompt inputs successfully prepared for the next matching inference operation.
    std::shared_ptr<const opk::PromptSnapshot> inputsReadyForPrompt;

    /// Set by OpChain only for valid output tensors from the last successful inference.
    std::shared_ptr<const opk::PromptSnapshot> inferencePrompt;

    /// Borrowed PCM windows valid only during this execution. opkinfer supplies
    /// pipelineAudioData as one complete mono Float32 16 kHz inference window.
    std::map<std::string, opk::PcmRingBuffer::View> pcmViews;

    const opk::PcmRingBuffer::View *getPcmView(const std::string &name) const {
        const auto it = pcmViews.find(name);
        return it == pcmViews.end() ? nullptr : &it->second;
    }

    /**
     * @brief Named media video frames for backend-aware frame sharing.
     *
     * VideoFrame preserves backend lifetime, memory type, nanosecond timestamp,
     * and explicit mapping semantics across the OpChain execution.
     */
    std::map<std::string, std::shared_ptr<opk::mediaio::VideoFrame>> videoFrames;

    /**
     * @brief Retrieves a named media video frame by name.
     *
     * @param name Name of the video frame.
     * @return Pointer to the VideoFrame, or nullptr if not found.
     */
    opk::mediaio::VideoFrame *getVideoFrame(const std::string &name) {
        auto it = videoFrames.find(name);
        if (it == videoFrames.end()) {
            return nullptr;
        }
        return it->second.get();
    }

    /**
     * @brief Retrieves a named media video frame by name.
     *
     * @param name Name of the video frame.
     * @return Pointer to the VideoFrame, or nullptr if not found.
     */
    const opk::mediaio::VideoFrame *getVideoFrame(const std::string &name) const {
        auto it = videoFrames.find(name);
        if (it == videoFrames.end()) {
            return nullptr;
        }
        return it->second.get();
    }

    /**
     * @brief Returns readable host planes, mapping a named frame once per context if needed.
     * The original frame stays available for GPU consumers. Returns nullptr on mapping failure.
     */
    const opk::mediaio::VideoFrame *getReadableVideoFrame(const std::string &name);

    /// Register each actual source image once per execution, including its PTS.
    uint64_t videoFrameId(const std::string &name,
                          const open_perception_kit::metadata::ProducerInfoT &producer);
    void resetVideoFrameIds() {
        videoFrameIds.clear();
    }

    static uint64_t appendVideoSource(open_perception_kit::FrameResults &results,
                                      const std::string &inferId,
                                      const open_perception_kit::metadata::ProducerInfoT &producer,
                                      const uint32_t width,
                                      const uint32_t height,
                                      const uint64_t timestampNs);

    /**
     * @brief Image crops for the inference loop.
     *
     * Populated by preprocessing operations to define which regions of the frame
     * should be sent for inference. The inference operation processes each crop and
     * clears the vector when the loop completes.
     */
    std::vector<opk::PixelRect> inferenceImageCrops;
    /**
     * @brief Object IDs corresponding to each image crop for traceability.
     */
    std::vector<uint64_t> inferenceImageCropIds;
    /**
     * Retains selected crop rectangles and their matching object IDs in their original order.
     * @param detectionKeepMask One flag per pending crop, in crop order. True retains the crop.
     */
    void retainSelectedImageCrops(const std::vector<bool> &detectionKeepMask);

    /**
     * @brief Number of output tensors produced by the last inference.
     */
    size_t inferenceOutputTensorCount = 0;
    /**
     * @brief Output tensors from the last inference.
     *
     * Up to MaxTensorCount tensors, indexed by tensor index in the model.
     */
    std::array<opk::TensorView, opk::MaxTensorCount> inferenceOutputTensors{};
    /**
     * @brief Information about the last inference execution (timing, etc.).
     */
    opk::InferenceInfo inferenceInfo;

    /**
     * @brief The final FrameResults output object populated during execution.
     *
     * Postprocessing operations write detection results, classifications, segmentations,
     * and other perception data into this structure.
     */
    open_perception_kit::FrameResults *frameResults = nullptr;

  private:
    std::map<std::shared_ptr<opk::mediaio::VideoFrame>, uint64_t> videoFrameIds;
    std::map<std::shared_ptr<opk::mediaio::VideoFrame>, std::shared_ptr<opk::mediaio::VideoFrame>>
        readableVideoFrames;
};

} // namespace opk::op
