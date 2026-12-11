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

#include "preproc/GenericAudioTensorBuilder.h"
#include "preproc/CpuLogMelSpectrogram.h"
#include "preproc/CpuPcmPreEmphasis.h"
#include "preproc/CpuPcmPadding.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <variant>
#include <memory>

namespace opk::stdop::preproc {
namespace {

struct PcmPaddingConfig {
    size_t leftSamples;
    size_t rightSamples;
};

class PcmCopy {
  public:
    PcmCopy(const size_t sampleCount,
            const size_t contextSampleCount,
            const double normalizationEpsilon,
            const std::optional<float> preEmphasisCoefficient,
            const std::optional<PcmPaddingConfig> padding)
        : sampleCount_(sampleCount), normalizationEpsilon_(normalizationEpsilon),
          context_(contextSampleCount, 0.0f),
          leftPadding_(padding ? padding->leftSamples : 0),
          rightPadding_(padding ? padding->rightSamples : 0) {

        if (preEmphasisCoefficient)
            preEmphasis_.emplace(*preEmphasisCoefficient);
        if (padding)
            padding_.emplace(leftPadding_, rightPadding_);
    }

    size_t getRequiredAudioSamples() const {
        return sampleCount_ - context_.size() - leftPadding_ - rightPadding_;
    }

    size_t getOutputCount() const {
        return sampleCount_;
    }

    bool process(const PcmRingBuffer::View &pcm,
                 const std::span<uint8_t> destination,
                 const size_t hopSampleCount,
                 const bool discontinuity) {
        if (!destination.data() || destination.size() != sampleCount_ * sizeof(float) ||
            pcm.size() != getRequiredAudioSamples())
            return false;

        // The builder validates finite PCM and computes its RMS before conversion.
        if (normalizationEpsilon_ > 0)
            return normalizePcm(pcm, destination);
        if (preEmphasis_ || padding_)
            return preparePcm(pcm, destination, hopSampleCount, discontinuity);
        return copyPcm(pcm, destination, hopSampleCount, discontinuity);
    }

  private:
    bool normalizePcm(const PcmRingBuffer::View &pcm,
                      const std::span<uint8_t> destination) const {
        const auto first = pcm.first();
        const auto second = pcm.second();
        // Double reductions avoid overflow for finite Float32 input. Read the
        // borrowed window without modifying it or assuming tensor alignment.
        double mean = 0;
        for (const float value : first)
            mean += value;
        for (const float value : second)
            mean += value;
        mean /= static_cast<double>(sampleCount_);
        double squared = 0;
        for (const auto segment : {first, second})
            for (const float value : segment) {
                const double centered = static_cast<double>(value) - mean;
                squared += centered * centered;
            }
        const double denominator = std::max(
            std::sqrt(squared / static_cast<double>(sampleCount_ - 1)), normalizationEpsilon_);
        size_t index = 0;
        for (const auto segment : {first, second})
            for (const float value : segment) {
                const float normalized =
                    static_cast<float>((static_cast<double>(value) - mean) / denominator);
                std::memcpy(
                    destination.data() + index++ * sizeof(float), &normalized, sizeof(float));
            }
        return true;
    }

    bool preparePcm(const PcmRingBuffer::View &pcm,
                    const std::span<uint8_t> destination,
                    const size_t hopSampleCount,
                    const bool discontinuity) {
        const auto first = pcm.first();
        const auto second = pcm.second();
        // This path writes Float32 values directly; byte-copy paths below allow
        // unaligned storage. Reject misalignment before constructing the typed span.
        if (reinterpret_cast<std::uintptr_t>(destination.data()) % alignof(float) != 0)
            return false;

        if (preEmphasis_ && (hopSampleCount != getRequiredAudioSamples() ||
            (!discontinuity && nextPosition_ && *nextPosition_ != pcm.beginPosition())))
            return false;

        auto *const output = reinterpret_cast<float *>(destination.data());
        const std::span<float> outputSamples(output, sampleCount_);
        const auto pcmDestination = outputSamples.subspan(leftPadding_, pcm.size());
        if (preEmphasis_) {
            const auto precedingSample = discontinuity ? std::nullopt : previousSample_;
            if (!preEmphasis_->process(pcm, pcmDestination, precedingSample))
                return false;
        } else if (!pcm.copyTo(pcmDestination)) {
            return false;
        }

        if (padding_ && !padding_->process(outputSamples))
            return false;

        if (preEmphasis_) {
            previousSample_ = second.empty() ? first.back() : second.back();
            nextPosition_ = pcm.endPosition();
        }

        return true;
    }

    bool copyPcm(const PcmRingBuffer::View &pcm,
                 const std::span<uint8_t> destination,
                 const size_t hopSampleCount,
                 const bool discontinuity) {
        const auto first = pcm.first();
        const auto second = pcm.second();
        if (!context_.empty()) {
            if (hopSampleCount != getRequiredAudioSamples() ||
                (!discontinuity && nextPosition_ && *nextPosition_ != pcm.beginPosition()))
                return false;
            if (discontinuity)
                std::fill(context_.begin(), context_.end(), 0.0f);
            std::memcpy(destination.data(), context_.data(), context_.size() * sizeof(float));
        }

        // Backend tensor storage need not be float-aligned.
        auto *const fresh = destination.data() + context_.size() * sizeof(float);
        if (!first.empty())
            std::memcpy(fresh, first.data(), first.size_bytes());
        if (!second.empty())
            std::memcpy(fresh + first.size_bytes(), second.data(), second.size_bytes());
        if (!context_.empty()) {
            std::memcpy(context_.data(),
                        destination.data() + (sampleCount_ - context_.size()) * sizeof(float),
                        context_.size() * sizeof(float));
            nextPosition_ = pcm.endPosition();
        }

        return true;
    }

    size_t sampleCount_;
    double normalizationEpsilon_;
    std::vector<float> context_;
    const size_t leftPadding_;
    const size_t rightPadding_;
    std::optional<CpuPcmPadding> padding_;
    std::optional<CpuPcmPreEmphasis> preEmphasis_;
    std::optional<uint64_t> nextPosition_;
    std::optional<float> previousSample_;
};

auto invalidConfiguration(const char *const message) {
    return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, message));
}

bool isNumber(const opk::AttributeMap &attributes, const char *const name) {
    return attributes.contains(name) &&
           (attributes.at(name).isInt() || attributes.at(name).isDouble());
}

bool readCount(const opk::AttributeMap &attributes, const char *const name, size_t &value) {
    if (!attributes.contains(name) || !attributes.at(name).isInt())
        return false;
    const auto count = attributes.getInt(name);
    if (count < 0 || static_cast<uint64_t>(count) > std::numeric_limits<size_t>::max())
        return false;
    value = static_cast<size_t>(count);
    return true;
}

opk::Result<decltype(LogMelSpectrogramConfig::normalization)>
readNormalization(const opk::AttributeMap &attributes) {
    const auto normalization = attributes.getObjectOrNull("normalization");
    if (!normalization || !normalization->contains("kind") || !normalization->at("kind").isString())
        return invalidConfiguration("logMel normalization requires an object with a kind");
    const auto &kind = normalization->getString("kind");
    if (kind == "none") {
        if (normalization->raw().size() != 1)
            return invalidConfiguration("Unnormalized logMel has no normalization parameters");
        return std::monostate{};
    }
    if (kind == "window") {
        if (normalization->raw().size() != 2 || !isNumber(*normalization, "epsilon"))
            return invalidConfiguration("Window normalization requires only epsilon");
        return LogMelSpectrogramConfig::WindowNormalization{normalization->getDouble("epsilon")};
    }
    if (kind == "rolling") {
        size_t historyFrames = 0;
        if (normalization->raw().size() != 3 || !isNumber(*normalization, "epsilon") ||
            !readCount(*normalization, "historyFrames", historyFrames))
            return invalidConfiguration(
                "Rolling normalization requires epsilon and integer historyFrames");
        return LogMelSpectrogramConfig::RollingNormalization{normalization->getDouble("epsilon"),
                                                             historyFrames};
    }
    return invalidConfiguration("Unknown logMel normalization kind");
}

opk::Result<LogMelSpectrogramConfig> readLogMelConfig(const opk::AttributeMap &attributes) {
    const auto config = attributes.getObjectOrNull("logMel");
    if (!config || attributes.contains("contextSampleCount") ||
        attributes.contains("pcmNormalization"))
        return invalidConfiguration(
            "logMel requires its complete frontend configuration without PCM context");
    for (const auto &[name, value] : config->raw()) {
        if (name != "windowSampleCount" && name != "fftSize" && name != "windowLengthSamples" &&
            name != "frameHopSamples" && name != "minFrequencyHz" && name != "maxFrequencyHz" &&
            name != "logOffset" && name != "layout" && name != "normalization" &&
            name != "spectrum" && name != "centerPadding" && name != "frameCount")
            return invalidConfiguration("Unknown logMel frontend attribute");
    }
    LogMelSpectrogramConfig frontend{};
    if (config->contains("spectrum")) {
        if (!config->at("spectrum").isString())
            return invalidConfiguration("logMel spectrum must be power or magnitude");
        const auto &spectrum = config->getString("spectrum");
        if (spectrum != "power" && spectrum != "magnitude")
            return invalidConfiguration("logMel spectrum must be power or magnitude");
        frontend.spectrum = spectrum == "power" ? LogMelSpectrogramConfig::Spectrum::Power
                                                : LogMelSpectrogramConfig::Spectrum::Magnitude;
    }
    if (config->contains("centerPadding")) {
        if (!config->at("centerPadding").isString())
            return invalidConfiguration("logMel centerPadding must be none or reflect");
        const auto &padding = config->getString("centerPadding");
        if (padding != "none" && padding != "reflect")
            return invalidConfiguration("logMel centerPadding must be none or reflect");
        frontend.centerPadding = padding == "none"
                                     ? LogMelSpectrogramConfig::CenterPadding::None
                                     : LogMelSpectrogramConfig::CenterPadding::Reflect;
    }
    if (config->contains("frameCount") &&
        (!readCount(*config, "frameCount", frontend.frameCount) || frontend.frameCount == 0))
        return invalidConfiguration("logMel frameCount must be a positive integer");
    if (!readCount(*config, "windowSampleCount", frontend.windowSampleCount) ||
        !readCount(*config, "fftSize", frontend.fftSize) ||
        !readCount(*config, "windowLengthSamples", frontend.windowLengthSamples) ||
        !readCount(*config, "frameHopSamples", frontend.frameHopSamples) ||
        !isNumber(*config, "minFrequencyHz") || !isNumber(*config, "maxFrequencyHz") ||
        !isNumber(*config, "logOffset") || !config->contains("layout") ||
        !config->at("layout").isString())
        return invalidConfiguration(
            "logMel requires integer sample counts, numeric frequencies/offset and layout");
    frontend.minFrequencyHz = config->getDouble("minFrequencyHz");
    frontend.maxFrequencyHz = config->getDouble("maxFrequencyHz");
    const double offset = config->getDouble("logOffset");
    if (!std::isfinite(offset) || offset <= 0 || offset > std::numeric_limits<float>::max())
        return invalidConfiguration(
            "logMel logOffset must be positive and representable as Float32");
    frontend.logOffset = static_cast<float>(offset);
    const auto &layout = config->getString("layout");
    if (layout != "time-major" && layout != "mel-major")
        return invalidConfiguration("logMel layout must be time-major or mel-major");
    frontend.layout = layout == "time-major" ? LogMelSpectrogramConfig::Layout::TimeMajor
                                             : LogMelSpectrogramConfig::Layout::MelMajor;
    const auto normalization = readNormalization(*config);
    if (!normalization)
        return tl::unexpected(normalization.error());
    frontend.normalization = *normalization;
    if (!frontend.isValid())
        return invalidConfiguration("Invalid logMel frontend configuration");
    return frontend;
}

opk::Result<size_t> readPcmContext(const opk::AttributeMap &attributes) {
    if (attributes.contains("contextSampleCount") && !attributes.at("contextSampleCount").isInt())
        return invalidConfiguration("Audio context sample count must be an integer");
    const auto count = attributes.getIntOrDefault("contextSampleCount", 0);
    if (count < 0 || count > 2147483647)
        return invalidConfiguration("Invalid audio context sample count");
    return static_cast<size_t>(count);
}

opk::Result<void> validateTensor(const opk::ModelInput &input,
                                 const opk::DataKind expectedKind,
                                 const size_t featureDimensions) {
    const auto &shape = input.shape;
    if (input.dataKind != expectedKind || input.valueType != opk::Dtype::Float32 ||
        shape.rank < featureDimensions || shape.rank > 8 ||
        input.matchShapeOutputIndex != opk::InvalidTensorIndex)
        return invalidConfiguration("Audio preprocessing requires a fixed Float32 audio tensor "
                                    "and logMel attributes only for AudioLogMel");
    for (size_t i = 0; i < shape.rank; ++i) {
        if (shape.dims[i] <= 0 || (i + featureDimensions < shape.rank && shape.dims[i] != 1))
            return invalidConfiguration("Audio tensors require positive feature dimensions and "
                                        "singleton leading dimensions");
    }
    return {};
}

struct PcmConversion {
    size_t contextSampleCount;
    double normalizationEpsilon = 0;
    std::optional<float> preEmphasisCoefficient;
    std::optional<PcmPaddingConfig> padding;
    std::unique_ptr<PcmCopy> kernel{};

    opk::Result<void> bind(const opk::ModelInput &input) {
        if (const auto valid = validateTensor(input, opk::DataKind::AudioPcm, 1); !valid)
            return valid;
        const auto samples = static_cast<size_t>(input.shape.dims[input.shape.rank - 1]);
        if (padding && (padding->leftSamples >= samples ||
                        padding->rightSamples >= samples - padding->leftSamples))
            return invalidConfiguration("PCM padding must leave room for audio samples");
        if (contextSampleCount >= samples || contextSampleCount > samples - contextSampleCount)
            return invalidConfiguration("Audio context must fit within the fresh sample window");
        if (normalizationEpsilon > 0 && samples < 2)
            return invalidConfiguration("PCM window normalization requires at least two samples");
        kernel = std::make_unique<PcmCopy>(
            samples, contextSampleCount, normalizationEpsilon, preEmphasisCoefficient, padding);
        return {};
    }
};

struct LogMelConversion {
    LogMelSpectrogramConfig config;
    std::unique_ptr<CpuLogMelSpectrogram> kernel{};

    opk::Result<void> bind(const opk::ModelInput &input) {
        if (const auto valid = validateTensor(input, opk::DataKind::AudioLogMel, 2); !valid)
            return valid;
        const auto &shape = input.shape;
        const bool timeMajor = config.layout == LogMelSpectrogramConfig::Layout::TimeMajor;
        const auto melBins = static_cast<size_t>(shape.dims[shape.rank - (timeMajor ? 1 : 2)]);
        const auto frames = static_cast<size_t>(shape.dims[shape.rank - (timeMajor ? 2 : 1)]);
        auto candidate = std::make_unique<CpuLogMelSpectrogram>();
        if (!candidate->configure(config, melBins))
            return invalidConfiguration("Unsupported AudioLogMel bins or frontend configuration");
        if (frames != candidate->getOutputCount() / melBins)
            return invalidConfiguration("AudioLogMel tensor frames disagree with its PCM window");
        kernel = std::move(candidate);
        return {};
    }
};

} // namespace

struct GenericAudioTensorBuilder::Impl {
    // Each alternative owns the configuration and kernel for one conversion contract.
    std::optional<std::variant<PcmConversion, LogMelConversion>> conversion{PcmConversion{
        .contextSampleCount = 0, .preEmphasisCoefficient = std::nullopt, .padding = std::nullopt}};
};

GenericAudioTensorBuilder::GenericAudioTensorBuilder() : impl_(std::make_unique<Impl>()) {}
GenericAudioTensorBuilder::~GenericAudioTensorBuilder() = default;

void GenericAudioTensorBuilder::resetBinding() {
    if (impl_->conversion)
        std::visit([](auto &conversion) { conversion.kernel.reset(); }, *impl_->conversion);
}

opk::Result<void> GenericAudioTensorBuilder::configure(const opk::AttributeMap &attributes) {
    impl_->conversion.reset();
    if (attributes.contains("logMel")) {
        const auto config = readLogMelConfig(attributes);
        if (!config)
            return tl::unexpected(config.error());

        if (attributes.contains("preEmphasis"))
            return invalidConfiguration(
                "preEmphasis currently supports only PCM tensor preparation");

        if (attributes.contains("pcmPadding"))
            return invalidConfiguration("pcmPadding supports only PCM tensor preparation");

        impl_->conversion.emplace(LogMelConversion{.config = *config});
    } else {
        const auto context = readPcmContext(attributes);
        if (!context)
            return tl::unexpected(context.error());

        double epsilon = 0;
        if (attributes.contains("pcmNormalization")) {
            const auto normalization = attributes.getObjectOrNull("pcmNormalization");
            if (!normalization || !normalization->contains("kind") ||
                !normalization->at("kind").isString())
                return invalidConfiguration("pcmNormalization requires an object with a kind");
            const auto &kind = normalization->getString("kind");

            if (kind == "window") {
                if (normalization->raw().size() != 2 || !isNumber(*normalization, "epsilon"))
                    return invalidConfiguration("PCM window normalization requires only epsilon");
                epsilon = normalization->getDouble("epsilon");
                if (!std::isfinite(epsilon) || epsilon <= 0 || *context != 0)
                    return invalidConfiguration(
                        "PCM window normalization requires finite positive epsilon and no context");
            } else if (kind != "none" || normalization->raw().size() != 1) {
                return invalidConfiguration("Invalid pcmNormalization kind or parameters");
            }

        }

        std::optional<float> preEmphasisCoefficient;
        if (attributes.contains("preEmphasis")) {
            if (!isNumber(attributes, "preEmphasis"))
                return invalidConfiguration("preEmphasis must be a number");

            const double coefficient = attributes.getDouble("preEmphasis");
            if (!std::isfinite(coefficient) || coefficient < 0 || coefficient > 1)
                return invalidConfiguration("preEmphasis must be finite and between zero and one");

            if (*context != 0 || epsilon > 0)
                return invalidConfiguration(
                    "preEmphasis does not yet support PCM context or window normalization");

            preEmphasisCoefficient = static_cast<float>(coefficient);
        }

        std::optional<PcmPaddingConfig> padding;
        if (attributes.contains("pcmPadding")) {
            const auto config = attributes.getObjectOrNull("pcmPadding");
            size_t left = 0;
            size_t right = 0;
            if (!config || config->raw().size() != 2 ||
                !readCount(*config, "leftSamples", left) ||
                !readCount(*config, "rightSamples", right) ||
                left > 2147483647u || right > 2147483647u)
                return invalidConfiguration("pcmPadding requires nonnegative leftSamples and rightSamples");
            if (*context != 0 || epsilon > 0)
                return invalidConfiguration("pcmPadding does not yet support PCM context or window normalization");
            padding = PcmPaddingConfig{left, right};
        }

        impl_->conversion.emplace(PcmConversion{
            .contextSampleCount = *context,
            .normalizationEpsilon = epsilon,
            .preEmphasisCoefficient = preEmphasisCoefficient,
            .padding = padding,
        });
    }
    return {};
}

opk::Result<void> GenericAudioTensorBuilder::bind(const opk::ModelInput &input) {
    resetBinding();
    if (!impl_->conversion)
        return invalidConfiguration("Audio tensor builder has no valid configuration");
    return std::visit([&input](auto &conversion) { return conversion.bind(input); },
                      *impl_->conversion);
}

size_t GenericAudioTensorBuilder::getRequiredAudioSamples() const {
    if (!impl_->conversion)
        return 0;
    return std::visit(
        [](const auto &conversion) {
            return conversion.kernel ? conversion.kernel->getRequiredAudioSamples() : size_t{0};
        },
        *impl_->conversion);
}

opk::Result<double> GenericAudioTensorBuilder::build(const PcmRingBuffer::View &pcm,
                                                     uint8_t *const destination,
                                                     const size_t hopSampleCount,
                                                     const bool discontinuity) {
    double squared = 0;
    const bool success =
        destination && impl_->conversion &&
        std::visit(
            [&](auto &conversion) {
                if (!conversion.kernel || pcm.size() == 0 ||
                    pcm.size() != conversion.kernel->getRequiredAudioSamples())
                    return false;
                // Combine validation and RMS over the original scheduled samples,
                // excluding retained context and before any normalization.
                for (const auto segment : {pcm.first(), pcm.second()})
                    for (const float sample : segment) {
                        if (!std::isfinite(sample))
                            return false;
                        squared += static_cast<double>(sample) * sample;
                    }
                return conversion.kernel->process(
                    pcm,
                    {destination, conversion.kernel->getOutputCount() * sizeof(float)},
                    hopSampleCount,
                    discontinuity);
            },
            *impl_->conversion);
    if (!success)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        "Audio preprocessing requires a complete finite PCM "
                                        "window, writable tensor and valid scheduled cadence"));
    return std::sqrt(squared / static_cast<double>(pcm.size()));
}

} // namespace opk::stdop::preproc
