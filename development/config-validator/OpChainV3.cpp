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

#include "ValidatorInternal.h"
#include "opk/OutputCapability.h"

#include <algorithm>
#include <format>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace opk::config::detail {
namespace {

constexpr std::string_view Postprocess = "opk-std-ops/GenericPostprocess";
using Ops = std::vector<opk::op::OpChainDescriptor::Op>;
using InstanceIndices = std::unordered_map<std::string, std::size_t>;
using opk::op::StageRole;

bool isPreprocess(const opk::op::OpChainDescriptor::Op &op) {
    return op.role == StageRole::ImagePreprocess;
}

bool isTerminalPostprocess(const opk::op::OpChainDescriptor::Op &op) {
    return op.role == StageRole::Postprocess;
}

std::optional<std::string> stringAttribute(const opk::AttributeMap &attributes,
                                           std::string_view key) {
    if (const auto value = attributes.raw().find(std::string(key));
        value != attributes.raw().end() && value->second.isString())
        return value->second.asString();
    return std::nullopt;
}

std::optional<double> numberAttribute(const opk::AttributeMap &attributes, std::string_view key) {
    if (const auto value = attributes.raw().find(std::string(key));
        value != attributes.raw().end() && (value->second.isInt() || value->second.isDouble()))
        return value->second.asDouble();
    return std::nullopt;
}

void addStageIssue(ValidationReport &report,
                   std::string_view source,
                   std::size_t index,
                   std::string message) {
    report.issues.push_back(makeIssue("opchain.v3.builtin-stage",
                                      ValidationPhase::Descriptor,
                                      source,
                                      std::format("/ops/{}", index),
                                      std::move(message)));
}

void validateControlCharacters(ValidationReport &report,
                               const opk::op::OpChainDescriptor &descriptor,
                               std::string_view source) {
    validateControlFreeString(report, descriptor.name, source, "/name", "common.v1.name-control");
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        const std::string base = std::format("/ops/{}", index);
        validateControlFreeString(report, op.id, source, base + "/id", "opchain.v3.op-id-control");
        if (const auto modelDescriptor = stringAttribute(op.attributes, "modelDescriptor")) {
            validateControlFreeString(report,
                                      *modelDescriptor,
                                      source,
                                      base + "/attributes/modelDescriptor",
                                      "opchain.v3.model-descriptor-control");
        }
        if (op.id == Postprocess &&
            stringAttribute(op.attributes, "parser") == "PaddleOcrRecognitionParser") {
            if (const auto dictionary = stringAttribute(op.attributes, "dictionaryFile")) {
                validateControlFreeString(report,
                                          *dictionary,
                                          source,
                                          base + "/attributes/dictionaryFile",
                                          "opchain.v3.dictionary-file-control");
            }
        }
    }
}

void validateLoopGroups(ValidationReport &report,
                        const opk::op::OpChainDescriptor &descriptor,
                        std::string_view source) {
    struct Run {
        std::size_t first;
        std::size_t count;
    };

    std::unordered_map<std::size_t, Run> runs;
    std::unordered_set<std::size_t> closed;
    std::optional<std::size_t> previous;

    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        std::optional<std::size_t> loopId = descriptor.ops[index].loopId;
        if (loopId.has_value() && *loopId == 0) {
            report.issues.push_back(makeIssue("opchain.v3.loop-group",
                                              ValidationPhase::Descriptor,
                                              source,
                                              std::format("/ops/{}/loopId", index),
                                              "loop ID must be positive when present"));
            loopId.reset();
        }

        if (loopId != previous && previous.has_value())
            closed.insert(*previous);

        if (loopId.has_value()) {
            auto run = runs.try_emplace(*loopId, Run{index, 0}).first;
            if (closed.contains(*loopId) && loopId != previous) {
                report.issues.push_back(
                    makeIssue("opchain.v3.loop-group",
                              ValidationPhase::Descriptor,
                              source,
                              std::format("/ops/{}/loopId", index),
                              "loop ID is reused after its contiguous group ended",
                              std::format("/ops/{}/loopId", run->second.first)));
            }
            ++run->second.count;
        }
        previous = loopId;
    }

    for (const auto &[loopId, run] : runs) {
        if (run.count >= 2)
            continue;
        report.issues.push_back(makeIssue("opchain.v3.loop-group",
                                          ValidationPhase::Descriptor,
                                          source,
                                          std::format("/ops/{}/loopId", run.first),
                                          std::format("loop group {} must contain at least two "
                                                      "operations",
                                                      loopId)));
    }
}

InstanceIndices validateInstanceIds(ValidationReport &report,
                                    const opk::op::OpChainDescriptor &descriptor,
                                    std::string_view source) {
    InstanceIndices firstById;
    std::unordered_map<std::string, std::size_t> occurrences;
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        auto &occurrenceCount = occurrences[op.id];
        const std::size_t occurrence = occurrenceCount;
        ++occurrenceCount;
        const std::string instanceId = op.instanceId.empty()
                                           ? opk::op::makeDefaultInstanceId(op.id, occurrence)
                                           : op.instanceId;
        const auto [iterator, inserted] = firstById.try_emplace(instanceId, index);
        if (inserted)
            continue;
        report.issues.push_back(
            makeIssue("opchain.v3.instance-id",
                      ValidationPhase::Descriptor,
                      source,
                      std::format("/ops/{}/instanceId", index),
                      std::format("operation instance ID '{}' is duplicated", instanceId),
                      std::format("/ops/{}/instanceId", iterator->second)));
    }
    return firstById;
}

void validateStageStart(ValidationReport &report,
                        const Ops &ops,
                        std::size_t controller,
                        std::string_view source) {
    const auto loopId = ops[controller].loopId;
    if (loopId.has_value() && *loopId != 0 && controller > 0 &&
        ops[controller - 1].loopId == loopId) {
        report.issues.push_back(
            makeIssue("opchain.v3.stage-loop",
                      ValidationPhase::Descriptor,
                      source,
                      std::format("/ops/{}/loopId", controller),
                      "InferenceController must be the first operation in its loop group",
                      std::format("/ops/{}/loopId", controller - 1)));
    }
}

bool validateStageShape(ValidationReport &report,
                        const Ops &ops,
                        const InstanceIndices &instanceIndices,
                        std::size_t controller,
                        std::size_t end,
                        std::string_view source) {
    if (controller + 3 >= end) {
        addStageIssue(report, source, controller, "built-in stage is incomplete");
        return false;
    }
    if (!isPreprocess(ops[controller + 1])) {
        addStageIssue(
            report, source, controller + 1, "built-in stage must begin with preprocessing");
    }
    const auto inferenceOp =
        std::find_if(ops.begin() + static_cast<std::ptrdiff_t>(controller + 2),
                     ops.begin() + static_cast<std::ptrdiff_t>(end),
                     [](const auto &op) { return op.role == StageRole::Inference; });
    if (inferenceOp == ops.begin() + static_cast<std::ptrdiff_t>(end)) {
        addStageIssue(report, source, controller + 2, "preprocessing must precede inference");
        return false;
    }
    const auto inference = static_cast<size_t>(std::distance(ops.begin(), inferenceOp));
    if (inference + 1 >= end) {
        addStageIssue(report, source, inference, "inference requires a terminal postprocessor");
        return false;
    }
    const auto &image = ops[controller + 1];
    const auto target = stringAttribute(image.attributes, "inferenceInstance");
    // An explicit built-in image target has the same contract at adjacency.
    const bool builtInImage = image.id == "opk-std-ops/GenericImagePreprocess" ||
                              image.id == "opk-std-ops.so/GenericImagePreprocess";
    if (inference == controller + 2 && builtInImage && target) {
        const auto bound = instanceIndices.find(*target);
        if (bound == instanceIndices.end() || bound->second != inference ||
            image.loopId.value_or(0) != 0 || inferenceOp->loopId.value_or(0) != 0) {
            addStageIssue(report,
                          source,
                          controller + 1,
                          "explicit image binding requires its matching unlooped inference");
        }
    }
    if (inference != controller + 2) {
        const auto bound = target ? instanceIndices.find(*target) : instanceIndices.end();
        if (!isPreprocess(image) || bound == instanceIndices.end() || bound->second != inference) {
            addStageIssue(report,
                          source,
                          controller + 1,
                          "intervening input preprocessors require an explicit matching "
                          "image/inference binding");
        }
        for (size_t index = controller; index < end; ++index) {
            if (ops[index].loopId.value_or(0) != 0) {
                addStageIssue(
                    report, source, index, "explicit input preprocessing stages must be unlooped");
            }
        }
        for (size_t index = controller + 2; index < inference; ++index) {
            if (ops[index].role != StageRole::InputPreprocess) {
                addStageIssue(report,
                              source,
                              index,
                              "intervening built-in operations do not preserve the "
                              "input-preprocessor contract");
            }
        }
        // Concrete input-preprocessor capabilities and bindings are validated at runtime.
    }
    if (!isTerminalPostprocess(ops[end - 1])) {
        addStageIssue(report,
                      source,
                      end - 1,
                      "built-in stage must end with a supported terminal postprocessor");
    }

    for (std::size_t index = inference + 1; index + 1 < end; ++index) {
        if (ops[index].role != StageRole::IntermediateProcess) {
            addStageIssue(report,
                          source,
                          index,
                          "only custom operations may occur between inference and postprocess");
        }
    }

    const auto first = ops.begin() + static_cast<std::ptrdiff_t>(controller + 1);
    const auto last = ops.begin() + static_cast<std::ptrdiff_t>(end);
    if (const auto count =
            [first, last](const auto &predicate) { return std::count_if(first, last, predicate); };
        count([](const auto &op) { return isPreprocess(op); }) != 1 ||
        count([](const auto &op) { return op.role == StageRole::Inference; }) != 1 ||
        count([](const auto &op) { return op.role == StageRole::Postprocess; }) !=
            (ops[end - 1].role == StageRole::Postprocess ? 1 : 0)) {
        addStageIssue(report,
                      source,
                      controller,
                      "built-in stage must contain exactly one preprocess and inference "
                      "operation followed by one terminal postprocess operation");
    }
    return true;
}

void validateStageLoop(ValidationReport &report,
                       const Ops &ops,
                       std::size_t controller,
                       std::size_t end,
                       std::string_view source) {
    if (const bool stageUsesLoop =
            std::any_of(ops.begin() + static_cast<std::ptrdiff_t>(controller),
                        ops.begin() + static_cast<std::ptrdiff_t>(end),
                        [](const auto &op) { return op.loopId.value_or(0) != 0; });
        !stageUsesLoop && !ops[controller].attributes.contains("sourceOp") &&
        !ops[controller].attributes.contains("sourceProducer")) {
        return;
    }

    const auto loopId = ops[controller].loopId;
    for (std::size_t index = controller; index < end; ++index) {
        if (loopId.has_value() && *loopId != 0 && ops[index].loopId == loopId)
            continue;
        report.issues.push_back(makeIssue(
            "opchain.v3.stage-loop",
            ValidationPhase::Descriptor,
            source,
            std::format("/ops/{}/loopId", index),
            "every operation in a looped built-in stage must share the controller's nonzero "
            "loop ID",
            std::format("/ops/{}/loopId", controller)));
    }
}

void validateStages(ValidationReport &report,
                    const opk::op::OpChainDescriptor &descriptor,
                    const InstanceIndices &instanceIndices,
                    std::string_view source) {
    const auto &ops = descriptor.ops;
    if (!ops.empty() && isPreprocess(ops.back()))
        addStageIssue(report, source, ops.size() - 1, "preprocessing must have a successor");

    for (std::size_t controller = 0; controller < ops.size(); ++controller) {
        if (ops[controller].role != StageRole::Controller)
            continue;

        validateStageStart(report, ops, controller, source);
        const auto nextController =
            std::find_if(ops.begin() + static_cast<std::ptrdiff_t>(controller + 1),
                         ops.end(),
                         [](const auto &op) { return op.role == StageRole::Controller; });
        const auto end = static_cast<std::size_t>(std::distance(ops.begin(), nextController));
        if (!validateStageShape(report, ops, instanceIndices, controller, end, source))
            continue;
        validateStageLoop(report, ops, controller, end, source);
    }
}

void validateOnnxThreadCount(ValidationReport &report,
                             const opk::op::OpChainDescriptor &descriptor,
                             std::string_view source) {
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        if (op.id != "opk-onnx-ops/Inference")
            continue;
        for (const auto *name : {"intraOpNumThreads", "interOpNumThreads"}) {
            if (!op.attributes.contains(name) || op.attributes.at(name).isInt())
                continue;
            report.issues.push_back(makeIssue(
                "opchain.v3.onnx-thread-count",
                ValidationPhase::Descriptor,
                source,
                std::format("/ops/{}/attributes/{}", index, name),
                std::format("{} must use integer notation, without a decimal point or exponent",
                            name)));
        }
    }
}

void validateTurnDetectorIntegers(ValidationReport &report,
                                  const opk::op::OpChainDescriptor &descriptor,
                                  const std::string_view source) {
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        if (op.id != "opk-std-ops/TurnDetector")
            continue;

        for (const auto *const attribute :
             {"hopSampleCount", "inputWindowSampleCount", "silenceMs", "retryMs", "maxAttempts"}) {
            if (!op.attributes.contains(attribute) || op.attributes.at(attribute).isInt())
                continue;

            report.issues.push_back(
                makeIssue("opchain.v3.turn-detector-integer",
                          ValidationPhase::Descriptor,
                          source,
                          std::format("/ops/{}/attributes/{}", index, attribute),
                          std::format("{} must use integer notation, without a decimal point or "
                                      "exponent",
                                      attribute)));
        }
    }
}

void validateThresholds(ValidationReport &report,
                        const opk::op::OpChainDescriptor &descriptor,
                        std::string_view source) {
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        if (op.id != Postprocess)
            continue;

        const auto parser = stringAttribute(op.attributes, "parser");
        if (!parser.has_value())
            continue;

        double defaultLow;
        double defaultHigh;
        if (*parser == "ModNetSegmentationParser") {
            defaultLow = 0.2;
            defaultHigh = 0.8;
        } else if (*parser == "PaddleOcrDetectionParser") {
            defaultLow = 0.6;
            defaultHigh = 0.8;
        } else {
            continue;
        }

        const double low = numberAttribute(op.attributes, "thresholdLow").value_or(defaultLow);
        if (const double high =
                numberAttribute(op.attributes, "thresholdHigh").value_or(defaultHigh);
            low < high) {
            continue;
        }

        report.issues.push_back(
            makeIssue("opchain.v3.threshold-order",
                      ValidationPhase::Descriptor,
                      source,
                      std::format("/ops/{}/attributes/thresholdHigh", index),
                      "effective thresholdLow must be lower than effective thresholdHigh",
                      std::format("/ops/{}/attributes/thresholdLow", index)));
    }
}

void validatePitchFrequencyLimits(ValidationReport &report,
                                  const opk::op::OpChainDescriptor &descriptor,
                                  const std::string_view source) {
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        if (op.id != Postprocess ||
            stringAttribute(op.attributes, "parser") != "PitchEstimationParser")
            continue;
        const auto minimum = numberAttribute(op.attributes, "minFrequencyHz");
        const auto maximum = numberAttribute(op.attributes, "maxFrequencyHz");
        if (!minimum.has_value() || !maximum.has_value() || *maximum >= *minimum)
            continue;
        report.issues.push_back(
            makeIssue("opchain.v3.pitch-frequency-order",
                      ValidationPhase::Descriptor,
                      source,
                      std::format("/ops/{}/attributes/maxFrequencyHz", index),
                      "maxFrequencyHz must be greater than or equal to minFrequencyHz",
                      std::format("/ops/{}/attributes/minFrequencyHz", index)));
    }
}

void validateLogMelIntegers(ValidationReport &report,
                            const opk::op::OpChainDescriptor &descriptor,
                            const std::string_view source) {
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        if (op.id != "opk-std-ops/GenericAudioPreprocess" || !op.attributes.contains("logMel") ||
            !op.attributes.at("logMel").isObject())
            continue;
        const auto logMel = op.attributes.getObject("logMel");
        if (!logMel || !logMel->contains("frameCount") || logMel->at("frameCount").isInt())
            continue;
        report.issues.push_back(
            makeIssue("opchain.v3.log-mel-integer",
                      ValidationPhase::Descriptor,
                      source,
                      std::format("/ops/{}/attributes/logMel/frameCount", index),
                      "frameCount must use integer notation, without a decimal point or exponent"));
    }
}

void validatePythonPayloadTypes(ValidationReport &report,
                                const opk::op::OpChainDescriptor &descriptor,
                                const std::string_view source) {
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        if (op.id != "opk-python-ops/PythonScript")
            continue;
        for (const char *const field : {"providedOutputs", "requiredInputs"}) {
            if (!op.attributes.contains(field) || !op.attributes.at(field).isArray())
                continue;
            const auto &entries = op.attributes.getArray(field);
            for (std::size_t entry = 0; entry < entries.size(); ++entry) {
                if (!entries[entry].isObject())
                    continue;
                const auto payload = stringAttribute(*entries[entry].asMapPtr(), "payloadType");
                if (payload && !opk::isKnownPayloadType(*payload))
                    report.issues.push_back(makeIssue(
                        "opchain.v3.python-payload-type",
                        ValidationPhase::Descriptor,
                        source,
                        std::format("/ops/{}/attributes/{}/{}/payloadType", index, field, entry),
                        std::format("unknown generated SDK payload type: {}", *payload)));
            }
        }
    }
}

void validateAudioParserIntegers(ValidationReport &report,
                                 const opk::op::OpChainDescriptor &descriptor,
                                 const std::string_view source) {
    for (std::size_t index = 0; index < descriptor.ops.size(); ++index) {
        const auto &op = descriptor.ops[index];
        if (op.id != Postprocess)
            continue;
        const auto parser = stringAttribute(op.attributes, "parser");
        if (parser != "VoiceActivityParser" && parser != "KeywordClassificationParser" &&
            parser != "PitchEstimationParser" && parser != "AudioEventClassificationParser")
            continue;
        for (const auto *const attribute : {"outputTensorIndex",
                                            "topK",
                                            "scoreIndex",
                                            "attackMs",
                                            "releaseMs",
                                            "binCount",
                                            "weightedRadius"}) {
            if (!op.attributes.contains(attribute) || op.attributes.at(attribute).isInt())
                continue;
            report.issues.push_back(
                makeIssue("opchain.v3.audio-parser-integer",
                          ValidationPhase::Descriptor,
                          source,
                          std::format("/ops/{}/attributes/{}", index, attribute),
                          std::format("{} must use integer notation", attribute)));
        }
    }
}

} // namespace

ValidationReport validateOpChainV3(const opk::op::OpChainDescriptor &descriptor,
                                   std::string_view source) {
    ValidationReport report;
    validateControlCharacters(report, descriptor, source);
    const auto instanceIndices = validateInstanceIds(report, descriptor, source);
    validateLoopGroups(report, descriptor, source);
    validateStages(report, descriptor, instanceIndices, source);
    validateOnnxThreadCount(report, descriptor, source);
    validateTurnDetectorIntegers(report, descriptor, source);
    validateThresholds(report, descriptor, source);
    validatePitchFrequencyLimits(report, descriptor, source);
    validateAudioParserIntegers(report, descriptor, source);
    validateLogMelIntegers(report, descriptor, source);
    validatePythonPayloadTypes(report, descriptor, source);
    report.sort();
    return report;
}

} // namespace opk::config::detail
