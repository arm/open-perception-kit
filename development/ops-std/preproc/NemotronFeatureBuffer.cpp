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

#include "NemotronFeatureBuffer.h"

#include "CpuAudioFeaturePadding.h"

#include <algorithm>

namespace opk::stdop::preproc {

opk::Result<void> NemotronFeatureBuffer::configure(const Config &config) {
    storage_.clear();
    reset();
    if (config.chunkFrames == 0 || config.chunkFrames % frameMultiple != 0 ||
        config.rightContextFrames % frameMultiple != 0 ||
        config.chunkFrames > config.capacityFrames ||
        config.rightContextFrames > config.capacityFrames - config.chunkFrames ||
        config.capacityFrames > storage_.max_size() / featuresPerFrame)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Feature buffering requires eight-frame groups and capacity for chunk plus lookahead"));

    try {
        storage_.resize(config.capacityFrames * featuresPerFrame);
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, error.what()));
    }

    config_ = config;
    return {};
}

void NemotronFeatureBuffer::reset() {
    head_ = 0;
    bufferedFrames_ = 0;
    nextFrame_ = 0;
    finished_ = false;
}

void NemotronFeatureBuffer::finish() { finished_ = true; }

size_t NemotronFeatureBuffer::availableInputFrames() const {
    return storage_.empty() || finished_ ? 0 : config_.capacityFrames - bufferedFrames_;
}

opk::Result<void> NemotronFeatureBuffer::append(const std::span<const float> features) {
    if (storage_.empty() || finished_)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Configure or reset feature buffering before appending"));

    if (features.size() % featuresPerFrame != 0 ||
        features.size() / featuresPerFrame > availableInputFrames())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Append whole feature frames that fit the available capacity"));

    if (features.empty())
        return {};

    const size_t frames = features.size() / featuresPerFrame;
    const size_t tail = (head_ + bufferedFrames_) % config_.capacityFrames;
    const size_t firstValues = std::min(frames, config_.capacityFrames - tail) * featuresPerFrame;
    std::copy_n(features.begin(), firstValues, storage_.begin() + tail * featuresPerFrame);
    std::copy(features.begin() + firstValues, features.end(), storage_.begin());
    bufferedFrames_ += frames;

    return {};
}

std::optional<NemotronFeatureBuffer::Window> NemotronFeatureBuffer::nextWindow() const {
    if (storage_.empty() || bufferedFrames_ == 0 ||
        (!finished_ && bufferedFrames_ < config_.chunkFrames + config_.rightContextFrames))
        return std::nullopt;

    const size_t valid = std::min(bufferedFrames_, config_.chunkFrames);
    const size_t lookahead = std::min(bufferedFrames_ - valid, config_.rightContextFrames);
    const size_t frames = valid + lookahead;
    const size_t padded = frames + (frameMultiple - frames % frameMultiple) % frameMultiple;

    return Window{nextFrame_, valid, lookahead, padded};
}

opk::Result<NemotronFeatureBuffer::Window>
NemotronFeatureBuffer::prepare(const std::span<float> destination) {
    const auto window = nextWindow();
    if (!window)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "No feature window is ready"));

    const size_t frames = window->validFrameCount + window->lookaheadFrameCount;
    const size_t firstFrames = std::min(frames, config_.capacityFrames - head_);
    const auto storage = std::span<const float>(storage_);
    const auto first = storage.subspan(head_ * featuresPerFrame, firstFrames * featuresPerFrame);
    const auto second = storage.first((frames - firstFrames) * featuresPerFrame);
    const auto result = CpuAudioFeaturePadding(featuresPerFrame, frameMultiple).process(first, second, destination);
    if (!result)
        return tl::unexpected(result.error());

    head_ = (head_ + window->validFrameCount) % config_.capacityFrames;
    bufferedFrames_ -= window->validFrameCount;
    nextFrame_ += window->validFrameCount;

    return *window;
}

} // namespace opk::stdop::preproc
