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

#include "op/OpChain.h"

#include "Log.h"
#include "Validator.h"
#include "opk/String.h"
#include "tools.h"

#include "op/ExecutionSelection.h"
#include "op/Op.h"
#include "op/OpChainDescriptor.h"
#include "op/PromptAdapter.h"
#include "perf/PerformanceMetrics.h"

#include <algorithm>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
using namespace opk::op;

namespace {

void clearInferenceOutputs(OpChainContext &context) {
    context.inferencePrompt.reset();
    context.inferenceOutputTensorCount = 0;
    context.inferenceOutputTensors = {};
}

} // namespace

OpChain::OpChain() = default;

OpChain::~OpChain() {
    clear();
}

void OpChain::clear() {
    filterSources.clear();
    declaredFilters.clear();
    pendingFilters.clear();
    hasExecuted = false;
    hasFilterConsumers = false;
    executionSelection.reset();
    for (auto &reference : opRefs) {
        reference.releaseInstance();
    }
    promptCaches.clear();
    roles.clear();
    opPtrs.clear();
    imageFeedbackResetPending.clear();
    inputsInvalidatedPending.clear();
    opRefs.clear();
}

const std::string &OpChain::getName() const {
    return this->name;
}

const std::string &OpChain::getDisplayName() const {
    return this->displayName;
}

const std::string &OpChain::getTask() const {
    return this->task;
}

const std::string &OpChain::getRuntime() const {
    return this->runtime;
}

std::vector<PromptConsumerCapability>
OpChain::promptCapabilities(const std::string_view instanceId,
                            const std::string_view sourceName) const {
    std::vector<PromptConsumerCapability> result;
    for (const auto *const operation : opPtrs) {
        const auto *const consumer = operation->as<OpInterfacePromptConsumer>();
        if (!consumer) {
            continue;
        }
        for (const auto &capability : consumer->promptCapabilities()) {
            if (consumer->acceptsPrompt(capability.format, instanceId, sourceName) &&
                std::find(result.begin(), result.end(), capability) == result.end()) {
                result.push_back(capability);
            }
        }
    }
    return result;
}

opk::Result<void> OpChain::validateInferenceRegion(const opk::InferenceRegion &region,
                                                   const uint32_t width,
                                                   const uint32_t height) const {
    // Full-frame restrictions apply to resolved pixels. Startup has no source
    // dimensions yet; set_caps must validate before admitting any video buffer.
    if (!region.explicitlyConfigured || !width || !height)
        return {};
    const auto pixels = region.resolve(width, height);
    if (!pixels)
        return tl::unexpected(pixels.error());
    const bool fullFrame =
        pixels->x == 0 && pixels->y == 0 && pixels->width == width && pixels->height == height;
    if (!fullFrame) {
        for (const auto *const op : opPtrs) {
            const auto *const consumer = op->as<OpInterfacePromptConsumer>();
            if (consumer && consumer->requiresFullFrameImage())
                return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                                "roi: prompt adapter " + op->instanceId +
                                                    " requires a full-frame image"));
        }
    }
    return {};
}

opk::Result<void> OpChain::validatePromptEdit(const opk::PromptSnapshot &snapshot) const {
    if (!snapshot.payload) {
        return {};
    }
    const auto *const destination = snapshot.destination();
    if (destination) {
        bool bound = false;
        for (const auto *const operation : opPtrs) {
            const auto *const consumer = operation->as<OpInterfacePromptConsumer>();
            if (consumer && consumer->acceptsPrompt(snapshot.payload->format(),
                                                    destination->inference_instance,
                                                    destination->source_name)) {
                bound = true;
                auto valid = consumer->validatePromptEdit(snapshot);
                if (!valid) {
                    return valid;
                }
            }
        }
        if (bound) {
            return {};
        }
    }
    return tl::unexpected(
        OPK_ERROR(opk::ErrorFlag::InvalidData, "No bound input accepts this prompt"));
}

bool OpChain::acceptsPrompt(const opk::PromptFormat format,
                            const std::string_view instanceId,
                            const std::string_view sourceName) const {
    return std::ranges::any_of(opPtrs, [format, instanceId, sourceName](const auto *const op) {
        const auto *const consumer = op->template as<OpInterfacePromptConsumer>();
        return consumer && consumer->acceptsPrompt(format, instanceId, sourceName);
    });
}

namespace {

opk::Result<size_t> audioInputWindow(const opk::ModelInput &input,
                                     const OpInterfaceAudioPreprocessor *const preprocessor) {
    const auto &shape = input.shape;
    const size_t featureDimensions = input.dataKind == opk::DataKind::AudioPcm ? 1 : 2;
    if (shape.rank < featureDimensions || shape.rank > 8)
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                      "Audio requires a fixed tensor with all feature dimensions"));
    for (size_t i = 0; i < shape.rank; ++i) {
        if (shape.dims[i] <= 0 || (i + featureDimensions < shape.rank && shape.dims[i] != 1))
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                          "Audio requires positive feature dimensions and singleton "
                          "batch/channel dimensions"));
    }
    size_t samples = preprocessor ? preprocessor->getRequiredAudioSamples() : 0;
    if (!preprocessor && input.dataKind == opk::DataKind::AudioPcm)
        samples = static_cast<size_t>(shape.dims[shape.rank - 1]);
    if (!samples)
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                        "Audio requires an adjacent preprocessor with a "
                                        "positive PCM window"));
    return samples;
}

} // namespace

std::vector<opk::OutputReference>
OpChain::getProvidedOutputs(const std::string_view inferId) const {
    std::vector<opk::OutputReference> result;
    for (const auto *op : opPtrs) {
        if (const auto *producer = op->as<OpInterfaceResultProducer>()) {
            for (const auto &output : producer->getProvidedOutputs()) {
                const opk::OutputReference reference{
                    output.payloadType, opk::producerInstanceId(inferId, op->instanceId)};
                if (!output.payloadType.empty() &&
                    std::ranges::find(result, reference) == result.end())
                    result.push_back(reference);
            }
        }
    }
    return result;
}

std::vector<opk::InputBinding>
OpChain::getRequiredInputs(const std::string_view inferId,
                           const std::vector<opk::InputBinding> &bindings) const {
    std::vector<opk::InputBinding> result;
    for (const auto *op : opPtrs) {
        if (const auto *consumer = op->as<OpInterfaceResultConsumer>()) {
            for (const auto &input : consumer->getRequiredInputs()) {
                if (input.sourceOp.empty())
                    result.push_back(
                        {op->instanceId,
                         input.inputId,
                         input.payloadType,
                         opk::resolveInputProducerId(input, op->instanceId, inferId, bindings)});
            }
        }
    }
    return result;
}

opk::Result<void>
OpChain::validateInputBindings(const std::vector<opk::InputBinding> &bindings) const {
    std::vector<std::pair<std::string, std::string>> seen;
    for (const auto &binding : bindings) {
        const auto key = std::pair{binding.consumerId, binding.inputId};
        if (std::ranges::find(seen, key) != seen.end())
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidData, "Duplicate input connection"));
        seen.push_back(key);
        bool declared = false;
        for (const auto *op : opPtrs) {
            if (op->instanceId != binding.consumerId)
                continue;
            if (const auto *consumer = op->as<OpInterfaceResultConsumer>()) {
                for (const auto &input : consumer->getRequiredInputs())
                    declared =
                        declared || (input.sourceOp.empty() && input.inputId == binding.inputId &&
                                     input.payloadType == binding.payloadType);
            }
        }
        if (!declared)
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidData,
                          "Input connection does not name a declared external input"));
    }
    return {};
}

std::vector<std::string> OpChain::membersSupportingDetectionFilter() const {
    std::vector<std::string> memberIds;
    for (const auto *op : opPtrs) {
        const auto *member = op->as<OpInterfaceDetectionFilter>();
        if (member && member->supportsDetectionFilter()) {
            memberIds.push_back(op->instanceId);
        }
    }
    return memberIds;
}

std::vector<opk::OutputReference>
OpChain::invalidateImageState(std::vector<opk::OutputReference> affected,
                              const std::string_view inferId,
                              const std::vector<opk::InputBinding> &bindings,
                              const ImageInvalidationScope scope,
                              const std::vector<std::string> &changedConsumers,
                              const opk::FilterSourceMap &declarations) {
    auto consumers = changedConsumers;
    if (scope == ImageInvalidationScope::SourceBasis) {
        pendingFilters.clear();
        hasExecuted = false;
    }
    for (const auto &output : affected) {
        if (!hasFilterConsumers)
            break; // Explicit typed result dependencies still run through the walk below.
        if (output.payloadType !=
            opk::outputCapability<open_perception_kit::metadata::FilteredDetectionsT>().payloadType)
            continue;
        if (!filterSources.contains(output.producerId) &&
            filterSources.size() >= opk::MaxInvalidationAddresses)
            throw std::length_error("Filter dependency limit exceeded");
        auto &sources = filterSources[output.producerId];
        const auto previous = filterConsumers(sources, inferId, bindings);
        consumers.insert(consumers.end(), previous.begin(), previous.end());
        const auto declared = declarations.find(output.producerId);
        sources.clear();
        pendingFilters.erase(output.producerId);
        declaredFilters.erase(output.producerId);
        if (declared != declarations.end()) {
            sources = declared->second;
            declaredFilters.insert(output.producerId);
            const auto next = filterConsumers(sources, inferId, bindings);
            consumers.insert(consumers.end(), next.begin(), next.end());
        } else if (hasExecuted) {
            pendingFilters[output.producerId] =
                std::set<std::string>(previous.begin(), previous.end());
        }
    }
    const auto isController = [&](const size_t index) {
        return roles[index] == StageRole::Controller ||
               (!roles[index] && opPtrs[index]->as<OpInterfaceController>());
    };
    bool tensorsInvalidated = false;
    std::set<std::string> invalidatedModels;
    for (size_t first = 0; first < opPtrs.size();) {
        size_t end = first + 1;
        const bool imageStage = isController(first);
        if (imageStage)
            while (end < opPtrs.size() && !isController(end))
                ++end;
        bool stageInvalidated = scope == ImageInvalidationScope::SourceBasis ||
                                (scope == ImageInvalidationScope::LocalRoi && imageStage);
        for (size_t index = first; index < end; ++index) {
            const auto *const op = opPtrs[index];
            // A real inference replaces outputs independently. A controller alone
            // does not: a custom consumer before that inference can still read them.
            const bool inference = op->as<OpInterfaceInference>() != nullptr;
            const bool changedInputs = inference && invalidatedModels.contains(op->instanceId);
            if (inference)
                tensorsInvalidated = false;
            bool invalidated = stageInvalidated || changedInputs ||
                               std::ranges::find(consumers, op->instanceId) != consumers.end();
            if (const auto *const consumer = op->as<OpInterfaceResultConsumer>()) {
                for (const auto &input : consumer->getRequiredInputs()) {
                    const opk::OutputReference source{
                        input.payloadType,
                        opk::resolveInputProducerId(input, op->instanceId, inferId, bindings)};
                    invalidated |= !source.producerId.empty() &&
                                   std::ranges::find(affected, source) != affected.end();
                }
            }
            // Only the controller's crop dependency changes the whole model
            // basis. A read-only postprocessor input affects its own outputs, not earlier
            // inference or sibling postprocessors sharing read-only tensors.
            if (imageStage && index == first)
                stageInvalidated = invalidated;
            const auto *const controller = op->as<OpInterfaceController>();
            const auto *const imageWriter = op->as<OpInterfaceImageInputPreprocessor>();
            invalidated |= tensorsInvalidated &&
                           (!controller || controller->usesInferenceOutputs()) &&
                           (!imageWriter || imageWriter->usesInferenceOutputs());
            if (!invalidated)
                continue;
            if (!op->as<OpInterfaceReadOnlyInferenceOutput>())
                tensorsInvalidated = true;
            inputsInvalidatedPending[index] = true;
            if (const auto *const writer = op->as<OpInterfaceInferenceInputPreprocessor>())
                invalidatedModels.emplace(writer->getInputBinding().inferenceInstance);
            if (imageWriter)
                invalidatedModels.emplace(imageWriter->getImageInputBinding().inferenceInstance);
            if (inference &&
                (imageStage || changedInputs || scope == ImageInvalidationScope::SourceBasis))
                imageFeedbackResetPending[index] = true;
            if (const auto *const producer = op->as<OpInterfaceResultProducer>())
                for (const auto &output : producer->getProvidedOutputs()) {
                    const opk::OutputReference address{
                        output.payloadType, opk::producerInstanceId(inferId, op->instanceId)};
                    if (std::ranges::find(affected, address) == affected.end())
                        affected.push_back(address);
                }
        }
        first = end;
    }
    return affected;
}

std::vector<std::string>
OpChain::filterConsumers(const std::vector<opk::OutputReference> &sources,
                         const std::string_view inferId,
                         const std::vector<opk::InputBinding> &bindings) const {
    std::vector<std::string> result;
    for (const auto *const op : opPtrs) {
        const auto *const filter = op->as<OpInterfaceDetectionFilter>();
        const auto *const consumer = op->as<OpInterfaceResultConsumer>();
        if (!filter || !filter->supportsDetectionFilter() || !consumer)
            continue;
        for (const auto &input : consumer->getRequiredInputs()) {
            const opk::OutputReference source{
                input.payloadType,
                opk::resolveInputProducerId(input, op->instanceId, inferId, bindings)};
            if (std::ranges::find(sources, source) != sources.end()) {
                result.push_back(op->instanceId);
                break;
            }
        }
    }
    return result;
}

opk::FilterSourceMap OpChain::currentFilterSources(const std::string_view inferId,
                                                   const std::vector<opk::InputBinding> &bindings,
                                                   const opk::FiltersSnapshot &updates) const {
    opk::FilterSourceMap result;
    if (!hasFilterConsumers)
        return result;
    for (const auto *const op : opPtrs) {
        const auto *const filter = op->as<OpInterfaceDetectionFilter>();
        const auto *const consumer = op->as<OpInterfaceResultConsumer>();
        if (!filter || !filter->supportsDetectionFilter() || !consumer)
            continue;
        const auto active = filter->detectionFilterActive(updates);
        if (!active)
            continue;
        auto &sources = result[opk::producerInstanceId(inferId, op->instanceId)];
        if (*active)
            for (const auto &input : consumer->getRequiredInputs()) {
                const auto producer =
                    opk::resolveInputProducerId(input, op->instanceId, inferId, bindings);
                if (!producer.empty())
                    sources.push_back({input.payloadType, producer});
            }
    }
    return result;
}

std::vector<opk::OutputReference>
OpChain::observeInputFilters(const open_perception_kit::FrameResults &results,
                             const std::string_view inferId,
                             const std::vector<opk::InputBinding> &bindings) {
    if (!hasFilterConsumers)
        return {};
    std::vector<std::string> consumers;
    results.for_each<open_perception_kit::metadata::FilteredDetectionsT>([&](const auto &record) {
        if (!record.layer || !record.layer->producer || record.layer->producer->instance_id.empty())
            return;
        const auto &producer = record.layer->producer->instance_id;
        if (declaredFilters.contains(producer))
            return;
        if (!filterSources.contains(producer) &&
            filterSources.size() >= opk::MaxInvalidationAddresses)
            throw std::length_error("Filter dependency limit exceeded");
        auto &sources = filterSources[producer];
        const opk::OutputReference source{record.source_payload_type, record.source_producer};
        if (std::ranges::find(sources, source) == sources.end()) {
            if (sources.size() >= opk::MaxInvalidationAddresses)
                throw std::length_error("Filter source limit exceeded");
            sources.push_back(source);
        }
        const auto pending = pendingFilters.find(producer);
        if (pending != pendingFilters.end())
            for (const auto &consumer : filterConsumers({source}, inferId, bindings))
                if (pending->second.insert(consumer).second)
                    consumers.push_back(consumer);
    });
    if (consumers.empty())
        return {};
    return invalidateImageState(
        {}, inferId, bindings, ImageInvalidationScope::DependenciesOnly, consumers);
}

opk::Result<size_t> OpChain::getRequiredAudioSamples() const {
    size_t required = 0;
    for (size_t index = 0; index < opPtrs.size(); ++index) {
        const auto *const inference = opPtrs[index]->as<OpInterfaceInference>();
        if (!inference)
            continue;
        const auto *const preprocessor =
            index > 0 ? opPtrs[index - 1]->as<OpInterfaceAudioPreprocessor>() : nullptr;
        for (const auto &input : inference->getModel().inputs) {
            if (input.dataKind != opk::DataKind::AudioPcm &&
                input.dataKind != opk::DataKind::AudioLogMel)
                continue;
            const auto samples = audioInputWindow(input, preprocessor);
            if (!samples)
                return tl::unexpected(samples.error());
            if (required && required != *samples)
                return tl::unexpected(
                    OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                              "Audio inputs in one OpChain must require the same PCM window size"));
            required = *samples;
        }
    }
    // The audio scheduler advances windows between executions of the whole chain.
    // An inner Op loop would keep reusing the same window instead.
    if (required && std::ranges::any_of(opPtrs, [](const Op *op) { return op->loopId != 0; }))
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                      "Audio scheduling requires an unlooped OpChain; remove loopId from its Ops"));
    return required;
}

opk::Result<void> OpChain::setupFromDescriptor(const opk::op::OpChainDescriptor &descriptor) {
    if (const auto validation = opk::config::validateOpChainSemantics(descriptor); !validation.ok())
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain, validation.toText()));

    clear();
    name = descriptor.name;
    displayName = descriptor.displayName;
    task = descriptor.task;
    runtime = descriptor.runtime;
    std::unordered_map<std::string, size_t> occurrences;
    executionSelection =
        std::make_unique<ExecutionSelection>(descriptor.execution.value_or(ExecutionDefaults{})
                                                 .preprocessing.value_or(ExecutionMode::Cpu));

    for (size_t opIndex = 0; opIndex < descriptor.ops.size(); ++opIndex) {
        const auto &op = descriptor.ops[opIndex];

        if (opk::utf8::count(op.id, '/') != 1) {
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidData,
                          fmt::format("Invalid library/operation factory key: [{}]", op.id)));
        }

        const std::string libName = opk::utf8::split(op.id, "/")[0];
        const std::string opName = opk::utf8::split(op.id, "/")[1];
        auto &occurrenceCount = occurrences[op.id];
        const size_t occurrence = occurrenceCount;
        ++occurrenceCount;
        const std::string instanceId =
            op.instanceId.empty() ? makeDefaultInstanceId(op.id, occurrence) : op.instanceId;

        auto loadedOperation = executionSelection->loadOperation(libName, opName, instanceId);
        if (!loadedOperation)
            return tl::unexpected(loadedOperation.error());
        auto &opRef = *loadedOperation;
        opRef->index = opIndex;
        opRef->loopId = op.loopId.value_or(0);

        auto configureResult = opRef->configureFromDescriptor(op.attributes, descriptor.directory);
        if (!configureResult) {
            return tl::unexpected(
                ExecutionSelection::operationError(*opRef, configureResult.error()));
        }

        if (!opRef->supportsStageRole(op.role)) {
            return tl::unexpected(OPK_ERROR(
                ErrorFlag::InvalidOpChain, "Unsupported stage role in Op ID: " + op.qualifiedId()));
        }

        add(opRef, op.role);
    }

    auto chainBindResult = bind();
    if (!chainBindResult) {
        return tl::unexpected(std::move(chainBindResult.error()));
    }

    for (size_t index = 0; index < opPtrs.size(); ++index) {
        const auto result =
            executionSelection->prepareDevice(*opPtrs[index], descriptor.ops[index].role);
        if (!result) {
            return result;
        }
    }

    opk::log::info("{}", opk::log::tools::enframe(this->toString(), "OpChain"));
    opk::log::notice("OpChain is valid\n");

    return {};
}

opk::Result<void> OpChain::setupFromFile(const std::string &filePath) {
    opk::log::info("Loading OpChain from file: [{}]\n", filePath);
    auto descResult = opk::op::OpChainDescriptor::fromFile(filePath);
    if (!descResult) {
        return tl::unexpected(std::move(descResult.error()));
    }

    return setupFromDescriptor(*descResult);
}

void OpChain::add(opk::op::OpRef &opRef, const std::optional<StageRole> role) {
    roles.push_back(role);
    opRefs.push_back(std::move(opRef));
}

// Validate the claims of all cooperating writers even when a vendor owns the image.
opk::Result<void>
OpChain::validateWritersBeforeInference(const size_t index,
                                        const OpInterfaceInference &inference) const {
    const std::span<Op *const> upstream{opPtrs.data(), index};
    size_t first = upstream.size();
    while (first > 0 && (!roles[first - 1] || roles[first - 1] == StageRole::InputPreprocess) &&
           upstream[first - 1]->as<OpInterfaceInferenceInputPreprocessor>()) {
        --first;
    }
    if (first == upstream.size() || first == 0 ||
        (roles[first - 1] && roles[first - 1] != StageRole::ImagePreprocess)) {
        return {};
    }
    const auto *const image = upstream[first - 1]->as<OpInterfaceImageInputPreprocessor>();
    if (!image) {
        return {};
    }
    const auto binding = image->getImageInputBinding();
    if (binding.inferenceInstance != opPtrs[index]->instanceId) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                        "Cooperating input writers require the bound inference"));
    }
    return validateInputPreprocessors(
        upstream.subspan(first), binding, inference.getModel().inputs.size());
}

opk::Result<void> OpChain::bind() {
    hasFilterConsumers = false;
    filterSources.clear();
    declaredFilters.clear();
    pendingFilters.clear();
    hasExecuted = false;
    promptCaches.clear();
    opPtrs.resize(opRefs.size());
    imageFeedbackResetPending.assign(opRefs.size(), false);
    inputsInvalidatedPending.assign(opRefs.size(), false);
    std::unordered_map<std::string, size_t> occurrences;
    std::vector<std::string> identities;
    for (size_t i = 0; i < opRefs.size(); i++) {
        opPtrs[i] = opRefs[i].get();
        const auto component = opPtrs[i]->libName + "/" + opPtrs[i]->opName;
        const auto occurrence = occurrences[component]++;
        if (auto *const cache = opPtrs[i]->as<PromptCacheOwner>()) {
            promptCaches.push_back(cache);
        }
        if (opPtrs[i]->instanceId.empty())
            opPtrs[i]->instanceId = makeDefaultInstanceId(component, occurrence);
        if (std::ranges::find(identities, opPtrs[i]->instanceId) != identities.end())
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Duplicate operation instance ID"));
        identities.push_back(opPtrs[i]->instanceId);
    }

    for (size_t i = 0; i < opPtrs.size(); i++) {
        if (const auto *producer = opPtrs[i]->as<OpInterfaceResultProducer>()) {
            for (const auto &output : producer->getProvidedOutputs())
                if (!opk::isKnownPayloadType(output.payloadType))
                    return tl::unexpected(
                        OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                                  "Output must name a generated SDK payload type"));
        }
        auto opBindResult = opPtrs[i]->bind(i, opPtrs);
        if (!opBindResult) {
            return tl::unexpected(
                ExecutionSelection::operationError(*opPtrs[i], opBindResult.error()));
        }
        if (const auto *const inference = opPtrs[i]->as<OpInterfaceInference>()) {
            const auto result = validateWritersBeforeInference(i, *inference);
            if (!result) {
                return result;
            }
        }
        if (const auto *consumer = opPtrs[i]->as<OpInterfaceResultConsumer>()) {
            if (const auto *const filter = opPtrs[i]->as<OpInterfaceDetectionFilter>();
                filter && filter->supportsDetectionFilter())
                hasFilterConsumers = true;
            std::vector<std::string> inputs;
            for (const auto &input : consumer->getRequiredInputs()) {
                if (input.inputId.empty() || !opk::isKnownPayloadType(input.payloadType) ||
                    std::ranges::find(inputs, input.inputId) != inputs.end() ||
                    (!input.sourceOp.empty() && !input.producerId.empty()))
                    return tl::unexpected(
                        OPK_ERROR(opk::ErrorFlag::InvalidOpChain, "Invalid input reference"));
                inputs.push_back(input.inputId);
                if (input.sourceOp.empty())
                    continue;
                bool found = false;
                for (size_t upstream = 0; upstream < i; ++upstream) {
                    if (opPtrs[upstream]->instanceId != input.sourceOp)
                        continue;
                    if (const auto *producer = opPtrs[upstream]->as<OpInterfaceResultProducer>()) {
                        for (const auto &output : producer->getProvidedOutputs())
                            found = found || output.payloadType == input.payloadType;
                    }
                }
                if (!found)
                    return tl::unexpected(OPK_ERROR(
                        opk::ErrorFlag::InvalidOpChain,
                        "Local input must name an earlier producer of the required payload type"));
            }
        }
    }

    return {};
}

size_t OpChain::firstWorkerIndexForLoop(const size_t index, const size_t loopId) const {
    size_t firstGroupIndex = index;
    while (firstGroupIndex > 0 && opPtrs[firstGroupIndex - 1]->loopId == loopId) {
        --firstGroupIndex;
    }

    // Skip the controller op. Loop groups are validated to have at least two ops.
    return firstGroupIndex + 1;
}

size_t OpChain::nextControllerIndex(size_t index) const {
    for (++index; index < opPtrs.size(); ++index) {
        if (roles[index] == StageRole::Controller ||
            (!roles[index] && opPtrs[index]->as<OpInterfaceController>())) {
            break;
        }
    }
    return index;
}

size_t OpChain::nextIndexAfterLoop(size_t index, const size_t loopId) const {
    while (index < opPtrs.size() && opPtrs[index]->loopId == loopId) {
        ++index;
    }
    return index;
}

opk::Result<OpSignal>
OpChain::executeStage(Op &op, OpChainContext &opChainContext, const bool inference) {
    std::shared_ptr<const opk::PromptSnapshot> prepared;
    if (inference) {
        prepared = std::exchange(opChainContext.inputsReadyForPrompt, nullptr);
        clearInferenceOutputs(opChainContext);
        if (prepared) {
            const auto *const destination = prepared->destination();
            if (!destination || destination->inference_instance != op.instanceId) {
                const auto error = OPK_ERROR(opk::ErrorFlag::InvalidData,
                                             "Prepared prompt targets another inference operation");
                return tl::unexpected(ExecutionSelection::operationError(op, error));
            }
        }
    }

    const auto result{op.process(opChainContext)};
    if (!result) {
        opChainContext.inputsReadyForPrompt.reset();
        clearInferenceOutputs(opChainContext);
        return tl::unexpected(ExecutionSelection::operationError(op, result.error()));
    }
    if (inference && *result == OpSignal::Continue &&
        opChainContext.inferenceOutputTensorCount != 0 &&
        opChainContext.inferenceOutputTensorCount <= opk::MaxTensorCount) {
        const auto end = opChainContext.inferenceOutputTensors.begin() +
                         opChainContext.inferenceOutputTensorCount;
        const bool validOutputs = std::all_of(opChainContext.inferenceOutputTensors.begin(),
                                              end,
                                              [](const auto &view) { return view.isValid(); });
        if (validOutputs) {
            opChainContext.inferencePrompt = std::move(prepared);
        }
    }

    return *result;
}

opk::Result<void> OpChain::execute(opk::op::OpChainContext &opChainContext,
                                   const bool waitForDeviceSetup) {
    opChainContext.inputsReadyForPrompt.reset();
    opChainContext.inferencePrompt.reset();
    const auto metricName = name.empty() ? std::string("opchain") : fmt::format("opchain/{}", name);
    OPK_PERF_SCOPE(metricName);

    if (executionSelection) {
        const auto ready{executionSelection->prepareFrame(waitForDeviceSetup)};
        if (!ready) {
            return tl::unexpected(ready.error());
        }
        if (!*ready) {
            return {};
        }
    }

    // The first preparer can abort an unprompted frame before later caches run.
    if (!opChainContext.prompt || !opChainContext.prompt->payload) {
        for (auto *const cache : promptCaches) {
            cache->clearPreparedPrompt();
        }
    }
    size_t currentIndex = 0;
    opChainContext.resetVideoFrameIds();

    while (currentIndex < opPtrs.size()) {
        Op *const op = opPtrs[currentIndex];
        const size_t loopId = op->loopId;

        opChainContext.imageFeedbackResetPending = imageFeedbackResetPending[currentIndex];
        opChainContext.inputsInvalidated = inputsInvalidatedPending[currentIndex];
        const bool inference = op->as<OpInterfaceInference>() != nullptr;
        const auto result = executeStage(*op, opChainContext, inference);
        // A backend acknowledges only a successful reset, not a skipped stage.
        if (!opChainContext.imageFeedbackResetPending)
            imageFeedbackResetPending[currentIndex] = false;
        if (!result) {
            return tl::unexpected(result.error());
        }
        inputsInvalidatedPending[currentIndex] = false;
        hasExecuted = true;

        switch (*result) {
        case OpSignal::SkipStage:
            opChainContext.inputsReadyForPrompt.reset();
            clearInferenceOutputs(opChainContext);
            currentIndex = nextControllerIndex(currentIndex);
            continue;
        case OpSignal::AbortChain:
            opChainContext.inputsReadyForPrompt.reset();
            clearInferenceOutputs(opChainContext);
            return {};
        case OpSignal::BreakLoop:
            opChainContext.inputsReadyForPrompt.reset();
            if (inference) {
                clearInferenceOutputs(opChainContext);
            }
            currentIndex =
                (loopId == 0) ? currentIndex + 1 : nextIndexAfterLoop(currentIndex, loopId);
            continue;
        case OpSignal::Continue:
            break;
        }

        const bool lastInChain = currentIndex + 1 == opPtrs.size();
        const size_t nextLoopId = lastInChain ? 0 : opPtrs[currentIndex + 1]->loopId;

        if (loopId != 0 && (lastInChain || nextLoopId != loopId)) {
            currentIndex = firstWorkerIndexForLoop(currentIndex, loopId);
        } else {
            ++currentIndex;
        }
    }

    opChainContext.inputsReadyForPrompt.reset();
    return {};
}
