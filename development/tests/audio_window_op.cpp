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

#include "op/Op.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>

namespace {
// A model-shaped test Op: verifies window delivery without a model or inference backend.
class AudioWindowOp final : public opk::op::Op, public opk::op::OpInterfaceInference {
    opk::Model model_;
    std::string trace_;
    mutable std::vector<float> input_;
    bool keyword_ = false;
    std::optional<float> streamBase_;
    std::array<float, 4> scores_{};

  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override {
        trace_ = attributes.getString("trace");
        keyword_ = attributes.getBoolOrDefault("keyword", false);
        opk::ModelInput input;
        input.dataKind = attributes.getBoolOrDefault("logmel", false) ? opk::DataKind::AudioLogMel
                                                                      : opk::DataKind::AudioPcm;
        const auto window = attributes.getIntOrDefault("window", 512);
        const auto batch = attributes.getIntOrDefault("batch", 1);
        if (window < std::numeric_limits<int>::min() || window > std::numeric_limits<int>::max() ||
            batch < std::numeric_limits<int>::min() || batch > std::numeric_limits<int>::max())
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidData, "Audio test dimensions exceed int range"));
        input.shape.rank = 2;
        input.shape.dims[0] = static_cast<int>(batch);
        input.shape.dims[1] = static_cast<int>(window);
        if (input.dataKind == opk::DataKind::AudioLogMel) {
            input.shape = opk::Shape(1, 24);
        }
        if (attributes.getBoolOrDefault("preprocessed", false))
            input_.assign(input.shape.getFullValueCount(), std::numeric_limits<float>::quiet_NaN());
        model_.inputs.push_back(input);
        if (attributes.contains("additionalAudioShape")) {
            std::vector<int64_t> dimensions;
            for (const auto &dimension : attributes.getArray("additionalAudioShape")) {
                if (!dimension.isInt() || dimension.asInt() < std::numeric_limits<int>::min() ||
                    dimension.asInt() > std::numeric_limits<int>::max())
                    return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                                    "Audio test dimensions exceed int range"));
                dimensions.push_back(dimension.asInt());
            }
            if (!input.shape.setFrom(dimensions))
                return tl::unexpected(
                    OPK_ERROR(opk::ErrorFlag::InvalidData, "Audio test rank exceeds eight"));
            model_.inputs.push_back(input);
        }
        return {};
    }
    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override {
        return {};
    }
    const opk::Model &getModel() const override {
        return model_;
    }
    uint8_t *getTensorDataAddress(size_t) const override {
        return reinterpret_cast<uint8_t *>(input_.data());
    }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override {
        const auto *window = context.getPcmView("pipelineAudioData");
        if (!window || !context.frameResults)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Missing audio context"));
        if (!input_.empty()) {
            for (const float value : input_) {
                if (!std::isfinite(value))
                    return tl::unexpected(
                        OPK_ERROR(opk::ErrorFlag::InvalidData, "Nonfinite preprocessed feature"));
            }
            if (context.audioFrontendFrameCount) {
                const auto &audio = context.inferenceInfo.audio;
                if (audio.discontinuity)
                    streamBase_ = input_[256];
                if (!streamBase_ || *context.audioFrontendFrameCount !=
                    (audio.windowEndSample - audio.windowStartSample) / 160)
                    return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid frontend window metadata"));
                for (size_t i = 0; i < input_.size(); ++i) {
                    const int64_t position = static_cast<int64_t>(audio.windowStartSample) - 256 + static_cast<int64_t>(i);
                    float expected = 0;
                    if (position >= 0 && static_cast<uint64_t>(position) < window->endPosition()) {
                        expected = *streamBase_ + static_cast<float>(position);
                        if (position)
                            expected -= 0.97f * (*streamBase_ + static_cast<float>(position - 1));
                    }
                    if (input_[i] != expected)
                        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Incorrect streaming frontend PCM"));
                }
            }
            std::fill(input_.begin(), input_.end(), std::numeric_limits<float>::quiet_NaN());
        }
        std::vector<float> samples(window->size());
        if (!window->copyTo(samples))
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid window"));
        std::ofstream trace(trace_, std::ios::app);
        const bool streaming = context.audioFrontendFrameCount.has_value();
        const auto &audio = context.inferenceInfo.audio;
        const auto begin = streaming ? audio.windowStartSample : window->beginPosition();
        const auto count = streaming ? audio.windowEndSample - begin : window->size();
        trace << begin << ' ' << count << ' ' << (streaming ? *streamBase_ + begin : samples.front()) << ' '
              << (streaming ? *streamBase_ + begin + count - 1 : samples.back()) << ' ' << audio.discontinuity << ' '
              << context.inferenceInfo.audio.hopSampleCount << ' '
              << (context.inferenceInfo.audio.windowStartTimestampNs
                      ? std::to_string(*context.inferenceInfo.audio.windowStartTimestampNs)
                      : "none")
              << ' '
              << (context.inferenceInfo.audio.windowEndTimestampNs
                      ? std::to_string(*context.inferenceInfo.audio.windowEndTimestampNs)
                      : "none");
        if (keyword_) {
            const auto &audio = context.inferenceInfo.audio;
            trace << ' ' << audio.sourceId << ' ' << audio.sessionId << ' ' << audio.segmentIndex
                  << ' ' << audio.sampleRateHz;
            scores_ = {.9f, .05f, .03f, .02f};
            const auto assessment = window->beginPosition() / audio.hopSampleCount % 3;
            if (assessment == 1)
                scores_.fill(.25f); // Valid window with no accepted keyword.
            if (assessment == 2)
                scores_ = {.05f, .9f, .03f, .02f}; // Ignored class wins.
            context.inferenceOutputTensorCount = 1;
            context.inferenceOutputTensors[0] = opk::TensorView(
                scores_.data(), sizeof(scores_), opk::Shape(1, 4), opk::Dtype::Float32, 1, 0);
        }
        if (context.audioFrontendFrameCount)
            trace << ' ' << *context.audioFrontendFrameCount;
        trace << '\n';
        if (!trace)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cannot write trace"));
        return opk::op::OpSignal::Continue;
    }
};
} // namespace
extern "C" void *opk_create_op_instance(const char *name) {
    if (!name || std::strcmp(name, "Window") != 0)
        return nullptr;
    return std::make_unique<AudioWindowOp>().release();
}
extern "C" void opk_delete_op_instance(void *instance) {
    std::unique_ptr<opk::op::Op> owner(static_cast<opk::op::Op *>(instance));
}
