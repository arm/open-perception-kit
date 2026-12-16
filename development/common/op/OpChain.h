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

#include "op/Op.h"
#include "op/OpChainDescriptor.h"
#include "op/OpRef.h"
#include "opk/InferenceRegion.h"
#include "opk/Result.h"

#include <map>
#include <set>
#include <string_view>
#include <vector>

namespace opk::op {

class ExecutionSelection;
struct PromptCacheOwner;

enum class ImageInvalidationScope { DependenciesOnly, LocalRoi, SourceBasis };

/**
 * @brief Container and executor for a chain of operations.
 *
 * An OpChain manages a sequence of operations (Ops) that are executed in order, with optional
 * looping behavior for grouped operations. Operations communicate through a shared OpChainContext.
 * The chain is typically loaded from a descriptor (JSON) and can be executed repeatedly.
 */
class OpChain {
    std::string name;
    std::string displayName;
    std::string task;
    std::string runtime;
    std::vector<opk::op::OpRef> opRefs;
    std::vector<opk::op::Op *> opPtrs;
    std::vector<PromptCacheOwner *> promptCaches;
    std::vector<std::optional<StageRole>> roles;
    Result<void> validateWritersBeforeInference(const size_t index,
                                                const OpInterfaceInference &inference) const;
    std::vector<bool> imageFeedbackResetPending;
    std::vector<bool> inputsInvalidatedPending;
    opk::FilterSourceMap filterSources;
    std::set<std::string> declaredFilters;
    std::map<std::string, std::set<std::string>> pendingFilters;
    bool hasExecuted = false;
    bool hasFilterConsumers = false; // Configured capability, refreshed by bind().
    std::vector<std::string> filterConsumers(const std::vector<opk::OutputReference> &sources,
                                             const std::string_view inferId,
                                             const std::vector<opk::InputBinding> &bindings) const;
    std::unique_ptr<ExecutionSelection> executionSelection;
    void clear();
    size_t firstWorkerIndexForLoop(const size_t index, const size_t loopId) const;
    size_t nextControllerIndex(size_t index) const;
    size_t nextIndexAfterLoop(size_t index, const size_t loopId) const;
    static opk::Result<OpSignal>
    executeStage(Op &op, OpChainContext &context, const bool inference);

  public:
    OpChain();
    /// Returns the instance IDs of configured members that accept an input detection filter.
    std::vector<std::string> membersSupportingDetectionFilter() const;
    /// Releases shared allocations before unloading any operation library.
    ~OpChain();

    /**
     * @brief Initializes the chain from an OpChainDescriptor.
     *
     * Loads operation definitions and creates Op instances from the descriptor.
     * Must be followed by bind() and then execute() can be called.
     *
     * @param descriptor Descriptor containing chain name and operation definitions.
     * @return Result indicating success or failure of setup.
     */
    opk::Result<void> setupFromDescriptor(const opk::op::OpChainDescriptor &descriptor);
    /**
     * @brief Initializes the chain by loading an OpChainDescriptor from a JSON file.
     *
     * Equivalent to loading JSON manually and calling setupFromDescriptor().
     *
     * @param jsonFile Path to JSON file containing OpChainDescriptor.
     * @return Result indicating success or failure of setup.
     */
    opk::Result<void> setupFromFile(const std::string &jsonFile);

    /**
     * @brief Gets the name of this chain.
     * @return Const reference to the chain name string.
     */
    const std::string &getName() const;
    const std::string &getDisplayName() const;
    const std::string &getTask() const;
    const std::string &getRuntime() const;
    std::vector<opk::OutputReference> getProvidedOutputs(const std::string_view inferId) const;
    std::vector<opk::InputBinding>
    getRequiredInputs(const std::string_view inferId,
                      const std::vector<opk::InputBinding> &bindings = {}) const;
    opk::Result<void> validateInputBindings(const std::vector<opk::InputBinding> &bindings) const;
    /// Copies configured restrictions; contained identifiers have static storage duration.
    std::vector<PromptConsumerCapability>
    promptCapabilities(const std::string_view instanceId, const std::string_view sourceName) const;
    Result<void> validatePromptEdit(const PromptSnapshot &snapshot) const;
    /// Checks adapter restrictions in resolved pixels. Unknown dimensions defer
    /// the check; callers must validate with actual source dimensions before execution.
    Result<void> validateInferenceRegion(const opk::InferenceRegion &region,
                                         const uint32_t width = 0,
                                         const uint32_t height = 0) const;
    bool acceptsPrompt(const opk::PromptFormat format,
                       const std::string_view instanceId,
                       const std::string_view sourceName) const;
    /// Stream-serialized invalidation through ordered stages and declared input edges.
    std::vector<opk::OutputReference> invalidateImageState(
        std::vector<opk::OutputReference> affected,
        const std::string_view inferId,
        const std::vector<opk::InputBinding> &bindings,
        const ImageInvalidationScope scope = ImageInvalidationScope::DependenciesOnly,
        const std::vector<std::string> &changedConsumers = {},
        const opk::FilterSourceMap &declarations = {});
    opk::FilterSourceMap currentFilterSources(const std::string_view inferId,
                                              const std::vector<opk::InputBinding> &bindings,
                                              const opk::FiltersSnapshot &updates) const;
    std::vector<opk::OutputReference>
    observeInputFilters(const open_perception_kit::FrameResults &results,
                        const std::string_view inferId,
                        const std::vector<opk::InputBinding> &bindings);
    /// PCM window required by the bound inference inputs; zero means no audio input.
    /// PCM and preprocessed log-mel inputs require static, agreeing PCM windows.
    /// Audio chains must be unlooped.
    opk::Result<size_t> getRequiredAudioSamples() const;
    /**
     * @brief Adds an operation reference to the chain.
     *
     * Typically used during manual construction before calling bind().
     *
     * @param opRef Reference to a dynamically-loaded operation.
     */
    void add(opk::op::OpRef &opRef, const std::optional<StageRole> role = std::nullopt);

    /**
     * @brief Binds all operations together and resolves inter-operation dependencies.
     *
     * Calls the bind() method on each operation, allowing them to discover and link
     * to other operations in the chain (e.g., an inference postprocessor finding the
     * upstream inference operation).
     *
     * Must be called after all operations are added, but before execute().
     *
     * @return Result indicating success or failure of binding.
     */
    opk::Result<void> bind();

    /**
     * @brief Executes the complete chain once.
     *
     * Processes all operations in sequence. If operations have loopId values, OpChain
     * uses OpSignal return values to continue, exit loop groups, or abort execution.
     *
     * @param opChainContext Mutable context passed to each operation's process() method.
     * @param waitForDeviceSetup Wait for GPU setup. Live-stream callers may pass false to skip
     * inference until the device is ready while continuing to forward video.
     * @return Result indicating success or failure of execution.
     */
    opk::Result<void> execute(opk::op::OpChainContext &opChainContext,
                              const bool waitForDeviceSetup = true);

    /**
     * @brief Generates a human-readable debug string representation of the chain.
     *
     * Shows each operation with its library name, operation name, and loop group (if any).
     *
     * @return String representation showing chain structure.
     */
    std::string toString() const {
        std::string ret;
        for (size_t i = 0; i < opPtrs.size(); i++) {
            auto op = opPtrs[i];
            if (op->loopId)
                ret += fmt::format("[{}]{}/{}\n", op->loopId, op->libName, op->opName);
            else
                ret += fmt::format("{}/{}\n", op->libName, op->opName);
        }
        return ret;
    }
};

} // namespace opk::op
