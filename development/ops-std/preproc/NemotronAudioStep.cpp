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

#include "NemotronAudioStep.h"

#include "CpuPcmPadding.h"

#include <algorithm>
#include <cassert>
#include <limits>

namespace opk::stdop::preproc {

opk::Result<void> NemotronAudioStep::configure(const Config &config) {
    pcm_.reset();
    reset();

    if (!config.chunkSamples || config.chunkSamples % frameHopSamples != 0 ||
        config.chunkSamples > std::numeric_limits<size_t>::max() - 2 * contextSamples ||
        config.capacitySamples < config.chunkSamples + 2 * contextSamples)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Nemotron requires whole 160-sample frames and capacity for chunk plus 512 samples"));

    config_ = config;
    pcm_ = std::make_unique<opk::PcmRingBuffer>(config.capacitySamples);

    return {};
}

void NemotronAudioStep::reset() {
    if (pcm_)
        pcm_->clear();
    previousSample_.reset();
    sourceOrigin_.reset();
    nextSample_ = 0;
    finished_ = false;
}

void NemotronAudioStep::finish() {
    finished_ = true;
}

size_t NemotronAudioStep::getInputSampleCount() const {
    return pcm_ ? config_.chunkSamples + 2 * contextSamples : 0;
}

size_t NemotronAudioStep::availableInputSamples() const {
    if (!pcm_ || finished_)
        return 0;
    const uint64_t retainedBegin = nextSample_ > contextSamples ? nextSample_ - contextSamples : 0;
    const auto needed = static_cast<size_t>(pcm_->endPosition() - retainedBegin);
    return pcm_->capacity() - needed;
}

opk::Result<void> NemotronAudioStep::append(const opk::PcmRingBuffer::View &newPcm) {
    if (!pcm_ || finished_)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Configure or reset NemotronAudioStep before appending"));

    if (newPcm.empty())
        return {};

    if (sourceOrigin_ && newPcm.beginPosition() != *sourceOrigin_ + pcm_->endPosition())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "NemotronAudioStep accepts only new contiguous PCM; reset on discontinuity"));

    if (newPcm.size() > availableInputSamples())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Drain ready windows or split input before appending more PCM"));

    const auto destination = pcm_->prepareAppend(newPcm.size());
    if (!destination)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cannot reserve PCM storage"));

    // Sizes are established above; the finite-PCM caller precondition also covers the predecessor.
    const auto filtered = preEmphasis_.process(newPcm, destination->first, destination->second,
                                               previousSample_);
    assert(filtered.has_value());
    if (!filtered) {
        reset();
        return tl::unexpected(filtered.error());
    }

    const bool committed = pcm_->commitAppend(newPcm.size());
    assert(committed);
    if (!committed) {
        reset();
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cannot commit PCM storage"));
    }

    if (!sourceOrigin_)
        sourceOrigin_ = newPcm.beginPosition();

    previousSample_ = newPcm.second().empty() ? newPcm.first().back() : newPcm.second().back();

    return {};
}

bool NemotronAudioStep::hasReadyWindow() const {
    if (!pcm_)
        return false;
    const uint64_t available = pcm_->endPosition() - nextSample_;
    return finished_ ? available >= frameHopSamples
                     : available >= config_.chunkSamples + contextSamples;
}

opk::Result<NemotronAudioStep::PreparedWindow>
NemotronAudioStep::prepare(const std::span<float> destination) {
    if (!hasReadyWindow() || destination.size() != getInputSampleCount())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "NemotronAudioStep requires a ready window and a full frontend tensor"));

    const auto available = pcm_->endPosition() - nextSample_;
    const size_t validSamples = static_cast<size_t>(std::min<uint64_t>(available, config_.chunkSamples))
                                / frameHopSamples * frameHopSamples;

    const uint64_t begin = nextSample_ > contextSamples ? nextSample_ - contextSamples : 0;
    const uint64_t end = nextSample_ + std::min<uint64_t>(available, config_.chunkSamples + contextSamples);

    const size_t leftPadding = nextSample_ < contextSamples ? contextSamples - nextSample_ : 0;

    const auto audio = pcm_->window(begin, static_cast<size_t>(end - begin));
    if (!audio)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Required Nemotron audio history is missing"));

    const size_t rightPadding = destination.size() - leftPadding - audio->size();
    if (!audio->copyTo(destination.subspan(leftPadding, audio->size())))
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Cannot copy prepared PCM"));

    const auto padded = CpuPcmPadding(leftPadding, rightPadding).process(destination);
    assert(padded.has_value()); // Counts partition the already validated destination.
    if (!padded)
        return tl::unexpected(padded.error());

    const PreparedWindow result{*sourceOrigin_ + nextSample_, validSamples, validSamples / frameHopSamples};
    nextSample_ += validSamples;

    return result;
}

} // namespace opk::stdop::preproc
