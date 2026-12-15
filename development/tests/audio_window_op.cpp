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
    bool features_ = false;
    std::vector<float> featuresData_;
    std::optional<float> streamBase_;
    std::array<float, 4> scores_{};

  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override {
        trace_ = attributes.getString("trace");
        keyword_ = attributes.getBoolOrDefault("keyword", false);
        features_ = attributes.getBoolOrDefault("features", false);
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
        if (features_) {
            const auto frames = context.audioFrontendFrameCount.value();
            featuresData_.resize(frames * 128);
            for (size_t f = 0; f < frames; ++f)
                std::fill_n(featuresData_.begin() + f * 128, 128, static_cast<float>(begin / 160 + f));
            context.inferenceOutputTensorCount = 1;
            context.inferenceOutputTensors[0] = opk::TensorView(featuresData_.data(), featuresData_.size() * sizeof(float),
                opk::Shape(1, static_cast<int>(frames), 128), opk::Dtype::Float32, 1, 0);
        }
        if (context.audioFrontendFrameCount)
            trace << ' ' << *context.audioFrontendFrameCount;
        trace << '\n';
        if (!trace)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cannot write trace"));
        return opk::op::OpSignal::Continue;
    }
};
// Resizable diar_step-shaped consumer; records real prepared inputs without a model artifact.
class FeatureStepOp final : public opk::op::Op, public opk::op::OpInterfaceInference,
                            public opk::op::OpInterfaceResizableInput {
    opk::Model model_;
    mutable std::vector<float> input_;
    std::string trace_;
    bool cacheEnabled_ = false;
    mutable std::vector<float> cache_;
    std::vector<float> embeddings_;
    std::vector<float> probabilities_;
    std::vector<float> frameProbabilities_;
  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override {
        trace_ = attributes.getString("trace");
        opk::ModelInput input;
        input.dataKind = opk::DataKind::RawTensorData;
        input.shape = opk::Shape(1, 104, 128);
        model_.inputs.push_back(input);
        cacheEnabled_ = attributes.getBoolOrDefault("cache", false);
        if (cacheEnabled_) {
            input.shape = opk::Shape(1, 0, 512);
            model_.inputs.push_back(input);
        }
        return {};
    }
    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override { return {}; }
    const opk::Model &getModel() const override { return model_; }
    uint8_t *getTensorDataAddress(size_t index) const override { return reinterpret_cast<uint8_t *>(index == 0 ? input_.data() : cache_.data()); }
    opk::Result<void> resizeInputTensor(const size_t index, const opk::Shape &shape) override {
        model_.inputs[index].shape = shape;
        (index == 0 ? input_ : cache_).resize(shape.getFullValueCount());
        return {};
    }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override {
        const auto &audio = context.inferenceInfo.audio;
        std::ofstream trace(trace_, std::ios::app);
        trace << audio.windowStartSample << ' ' << audio.windowEndSample << ' '
              << audio.discontinuity << ' ' << model_.inputs[0].shape.dims[1] << ' '
              << audio.windowStartTimestampNs.value_or(UINT64_MAX) << ' '
              << audio.windowEndTimestampNs.value_or(UINT64_MAX);
        for (size_t f = 0; f < input_.size() / 128; ++f)
            trace << ' ' << input_[f * 128];
        if (cacheEnabled_) {
            const size_t rows = cache_.size() / 512;
            const size_t current = input_.size() / (128 * 8);
            for (size_t row = 0; row < rows; ++row)
                if (cache_[row * 512] != static_cast<float>(row))
                    return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Incorrect retained cache embeddings"));
            embeddings_.resize(current * 512);
            for (size_t row = 0; row < current; ++row)
                std::fill_n(embeddings_.begin() + row * 512, 512, static_cast<float>(audio.windowStartSample / 1280 + row));
            probabilities_.assign((rows + current) * 8, 0.01f);
            frameProbabilities_.resize((rows + current) * 64);
            for (size_t i = 0; i < frameProbabilities_.size(); ++i)
                frameProbabilities_[i] = static_cast<float>(audio.windowStartSample / 160 * 8) +
                                         static_cast<float>(i) - static_cast<float>(rows * 64);
            context.inferenceOutputTensorCount = 3;
            context.inferenceOutputTensors[1] = opk::TensorView(frameProbabilities_.data(), frameProbabilities_.size() * sizeof(float),
                opk::Shape(1, static_cast<int>((rows + current) * 8), 8), opk::Dtype::Float32, 1, 0);
            context.inferenceOutputTensors[0] = opk::TensorView(embeddings_.data(), embeddings_.size() * sizeof(float),
                opk::Shape(1, static_cast<int>(current), 512), opk::Dtype::Float32, 1, 0);
            context.inferenceOutputTensors[2] = opk::TensorView(probabilities_.data(), probabilities_.size() * sizeof(float),
                opk::Shape(1, static_cast<int>(rows + current), 8), opk::Dtype::Float32, 1, 0);
            trace << ' ' << rows;
        }
        trace << '\n';
        if (!trace)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cannot write feature trace"));
        return opk::op::OpSignal::Continue;
    }
};
class ProbabilitySink final : public opk::op::Op {
    std::string trace_;
  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override {
        trace_ = attributes.getString("trace"); return {};
    }
    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override { return {}; }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override {
        const auto &view = context.inferenceOutputTensors[1];
        const auto shape = view.getShape();
        if (context.inferenceOutputTensorCount != 3 || shape.rank != 3 || shape.dims[2] != 8 ||
            context.audioFrontendFrameCount != static_cast<size_t>(shape.dims[1]) || !view.isValid())
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Invalid selected probabilities"));
        std::ofstream trace(trace_, std::ios::app);
        const auto &audio = context.inferenceInfo.audio;
        trace << audio.windowStartSample << ' ' << audio.windowEndSample << ' ' << shape.dims[1] << ' '
              << view.get(0) << ' ' << view.get(view.getCount() - 1) << '\n';
        if (!trace) return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cannot write selected probabilities"));
        return opk::op::OpSignal::Continue;
    }
};
} // namespace
extern "C" void *opk_create_op_instance(const char *name) {
    if (name && std::strcmp(name, "ProbabilitySink") == 0)
        return std::make_unique<ProbabilitySink>().release();
    if (name && std::strcmp(name, "FeatureStep") == 0)
        return std::make_unique<FeatureStepOp>().release();
    if (!name || std::strcmp(name, "Window") != 0)
        return nullptr;
    return std::make_unique<AudioWindowOp>().release();
}
extern "C" void opk_delete_op_instance(void *instance) {
    std::unique_ptr<opk::op::Op> owner(static_cast<opk::op::Op *>(instance));
}
