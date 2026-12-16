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

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "opk/AttributeMap.h"
#include "opk/Model.h"
#include "opk/OutputCapability.h"
#include "opk/Result.h"

#include "op/OpChainContext.h"

namespace opk::op {

enum class StageRole;

/**
 * @brief Scheduler signal returned by an operation after process() completes.
 */
enum class OpSignal {
    Continue,   ///< Continue with the next operation in the chain.
    BreakLoop,  ///< Skip the rest of the current loop group.
    AbortChain, ///< Stop executing the current chain without reporting an error.
    SkipStage   ///< Resume at the next controller, or finish if this is the last stage.
};

/**
 * @brief Interface for operations that provide tensor input/output information.
 *
 * Operations implementing this interface expose the inference model and tensor data
 * addresses for use by other operations in the chain.
 */
struct OpInterfaceInference {
    virtual ~OpInterfaceInference() = default;
    /**
     * @brief Retrieves the inference model associated with this operation.
     * @return Const reference to the Model object.
     */
    virtual const opk::Model &getModel() const = 0;
    /**
     * @brief Retrieves the memory address of a tensor by index.
     * @param index Tensor index in the model's output.
     * @return Pointer to tensor data at the specified index.
     */
    virtual uint8_t *getTensorDataAddress(size_t index) const = 0;
};

/// Optional string attributes whose file paths are relative to the OpChain descriptor.
struct OpInterfaceDescriptorFiles {
    virtual ~OpInterfaceDescriptorFiles() = default;
    virtual std::span<const std::string_view> descriptorFileAttributes() const = 0;
};

/// Marks an operation that selects work and controls execution of an inference stage.
struct OpInterfaceController {
    virtual ~OpInterfaceController() = default;
    /// Custom controllers conservatively retain the preceding tensor dependency.
    virtual bool usesInferenceOutputs() const {
        return true;
    }
};

/// Optional backend capability for graph-declared dynamic input dimensions.
struct OpInterfaceResizableInput {
    virtual ~OpInterfaceResizableInput() = default;
    /// Graph shapes before descriptor overrides or per-invocation resizing.
    virtual const Model &getDeclaredModel() const = 0;
    /// Synchronous between invocations. Preserves binding on failure; successful shape changes
    /// replace input storage. Callers must reacquire addresses and write every input element.
    virtual Result<void> resizeInputTensor(const size_t index,
                                           const opk::Shape &shape,
                                           const opk::Dtype dtype,
                                           const size_t maxBytes) = 0;
};

/// Exposes the scheduled PCM window required by the immediately following inference Op.
struct OpInterfaceAudioPreprocessor {
    virtual ~OpInterfaceAudioPreprocessor() = default;
    /// Scheduled PCM samples per execution; successive windows may overlap.
    virtual size_t getRequiredAudioSamples() const = 0;
};

/// Views into an Op's configured storage, valid until reconfiguration or destruction.
struct InferenceInputBinding {
    std::string_view inferenceInstance;
    std::string_view sourceName;
    std::span<const size_t> tensorIndices;
};

/// Primary image writer: publishes the actual source/crop/resize/padding in inferenceInfo.image.
/// The binding identifies the image tensor, unlike a cooperating conditioning-only writer.
struct OpInterfaceImageInputPreprocessor {
    virtual ~OpInterfaceImageInputPreprocessor() = default;
    virtual InferenceInputBinding getImageInputBinding() const = 0;
    /// Custom writers may consume previous output tensors; media-only writers opt out.
    virtual bool usesInferenceOutputs() const {
        return true;
    }
};

/// Cooperating input writer between primary image preparation and inference.
/// Implementations preserve the selected media, crops, image geometry and other input storage.
/// Only declared tensor inputs may be written; output views and prompt-consumption state may
/// change.
struct OpInterfaceInferenceInputPreprocessor {
    virtual ~OpInterfaceInferenceInputPreprocessor() = default;
    /// Available after configure(), before bind() is called on this operation.
    virtual InferenceInputBinding getInputBinding() const = 0;
};

/// Configured model-adapter restrictions, distinct from ingress decoder limits.
/// Zero numeric limits mean unspecified; an empty capability list means not advertised.
/// Format and contract strings have static storage duration.
struct PromptConsumerCapability {
    opk::PromptFormat format;
    std::string_view contract;
    opk::PromptLimits limits;
    size_t maxTokens = 0;
    bool operator==(const PromptConsumerCapability &) const = default;
};

/// Format support published by an input writer or one of its preparation providers.
struct PromptFormatSupport {
    virtual ~PromptFormatSupport() = default;
    /// Model-specific admission checks must be read-only with respect to streaming inference.
    virtual Result<void> validatePromptEdit(const PromptSnapshot &) const {
        return {};
    }
    /// Borrowed list valid until reconfiguration/destruction; empty means not advertised.
    virtual std::span<const PromptConsumerCapability> promptCapabilities() const {
        return {};
    }
    virtual bool acceptsPrompt(const opk::PromptFormat format,
                               const std::string_view inferenceInstance,
                               const std::string_view sourceName) const = 0;
};

/// Only a destination consuming the prompt can advertise a complete input route.
struct OpInterfacePromptConsumer : PromptFormatSupport {
    /// True when the adapter cannot map prompts into a cropped source image.
    virtual bool requiresFullFrameImage() const {
        return false;
    }
};

/** @brief Identifies a preprocessing Op that has only a CPU implementation. */
struct OpInterfaceCpuPreprocessor {
    virtual ~OpInterfaceCpuPreprocessor() = default;
};

/** @brief Optional backend contract for consuming caller-owned, CPU-accessible input tensors. */
struct OpInterfaceSharedInput {
    virtual ~OpInterfaceSharedInput() = default;

    /**
     * @brief Binds input storage without copying its contents.
     * @param index Input tensor index; its model shape and type remain unchanged.
     * @param data Contiguous storage of exactly the model input size.
     * @param owner Keeps the allocation and mapping alive until replaced or the backend closes.
     * Shared ownership keeps storage alive but does not synchronize readers and writers.
     * GPU writes must be complete and CPU-visible before binding. The caller must not
     * overwrite storage during synchronous inference. Unsupported bindings return an error without
     * changing the current binding.
     */
    virtual Result<void> setSharedInputStorage(const size_t index,
                                               const std::span<uint8_t> data,
                                               std::shared_ptr<void> owner) = 0;

    /**
     * @brief Ensures backend-owned input storage for CPU preprocessing to write into.
     * Switching from borrowed storage releases only this backend's shared reference.
     * Other owners retain their references; borrowed contents are neither copied nor modified.
     * Already-owned storage is unchanged. Failure preserves the current binding.
     * Call before CPU preprocessing the next input, once any previous inference using this
     * storage has finished. Then query the input address again.
     */
    virtual Result<void> setOwnedInputStorage(const size_t index) = 0;
};

/// Declares the typed results an Op can append to FrameResults.
struct OpInterfaceResultProducer {
    virtual ~OpInterfaceResultProducer() = default;
    virtual std::vector<opk::OutputCapability> getProvidedOutputs() const = 0;
};

/**
 * @brief Interface for operations that perform inference postprocessing.
 *
 * Operations implementing this interface are responsible for parsing inference output
 * tensors and populating typed FrameResults payloads, including successful empty results.
 */
struct OpInterfacePostprocessor : OpInterfaceResultProducer {};

// Promise that processing never replaces/mutates inference output tensors or
// their interpretation metadata. Unknown custom Ops are potential tensor writers.
struct OpInterfaceReadOnlyInferenceOutput {
    virtual ~OpInterfaceReadOnlyInferenceOutput() = default;
};

/**
 * @brief Interface for operations that declare typed FrameResults input requirements.
 */
struct OpInterfaceResultConsumer {
    virtual ~OpInterfaceResultConsumer() = default;
    virtual std::vector<opk::InputReference> getRequiredInputs() const = 0;
};

/** Reports whether this configured Op can filter its input detections. */
struct OpInterfaceDetectionFilter {
    /// Allows destruction through the detection filter interface.
    virtual ~OpInterfaceDetectionFilter() = default;
    /// Returns true when this instance can apply a filter in its current input configuration.
    virtual bool supportsDetectionFilter() const = 0;
    /// Unknown for custom implementations that cannot declare their current input scope.
    virtual std::optional<bool> detectionFilterActive(const opk::FiltersSnapshot &) const {
        return std::nullopt;
    }
};

/**
 * @brief Base interface for operations in an OpChain.
 *
 * An Op represents a processing unit that can be executed as part of a chain of operations.
 * Operations inherit from this interface and implement three lifecycle methods: configure,
 * bind, and process. Some operations may also implement optional interfaces like
 * OpInterfaceInference or OpInterfacePostprocessor for specialized interactions.
 */
struct Op {
    virtual ~Op() = default;

    /**
     * @brief Configures the operation with attributes from the OpChainDescriptor.
     *
     * Called during OpChain setup to initialize the operation with its configuration
     * parameters (e.g., model path, buffer names, inference settings).
     *
     * @param attributes AttributeMap containing operation-specific configuration.
     * @return Result indicating success or failure of configuration.
     */
    virtual Result<void> configure(const AttributeMap &attributes) = 0;

    /// Resolves declared file attributes before calling configure().
    Result<void> configureFromDescriptor(const AttributeMap &attributes,
                                         const std::filesystem::path &directory);

    /**
     * @brief Binds the operation to its position in the chain and to other operations.
     *
     * Called when the OpChain is built. Allows the operation to discover other operations
     * in the chain and establish references (e.g., finding an upstream inference op).
     *
     * @param index Position of this operation in the chain.
     * @param ops Vector of all operations in the chain; this op is at ops[index].
     * @return Result indicating success or failure of binding.
     */
    virtual Result<void> bind(size_t index, const std::vector<opk::op::Op *> &ops) = 0;

    /**
     * @brief Executes the operation once per OpChain loop iteration.
     *
     * Performs the operation's work (e.g., preprocessing, inference, postprocessing).
     * May read/write context state including bitmaps, tensors, and Perception objects.
     * Scheduler control is returned explicitly as an OpSignal.
     *
     * @param opChainContext Mutable context for sharing state across operations.
     * @return Continue, loop-break, or abort signal, or an error on failure.
     */
    virtual Result<OpSignal> process(OpChainContext &opChainContext) = 0;

    [[nodiscard]] open_perception_kit::metadata::ProducerInfoT
    producerInfo(std::string_view inferElementId,
                 std::string_view implementation,
                 std::string_view fallbackComponent) const;

    /// Checks the interfaces required by a declared use, not its position in the chain.
    bool supportsStageRole(const StageRole role) const;

    std::string libName;    ///< Name of the shared library providing this operation.
    std::string opName;     ///< Name of the operation class within the library.
    std::string instanceId; ///< Stable descriptor identity or deterministic fallback.
    size_t index = 0;       ///< Position of this operation in the OpChain.
    size_t loopId = 0;      ///< Loop group ID; ops with the same loopId execute in a loop.

    /**
     * @brief Safely casts this operation to a derived type.
     * @tparam T Derived type to cast to.
     * @return Pointer to the operation as type T, or nullptr if the cast is invalid.
     */
    template <class T> T *as() noexcept {
        return dynamic_cast<T *>(this);
    }

    /**
     * @brief Safely casts this operation to a derived type (const variant).
     * @tparam T Derived type to cast to.
     * @return Const pointer to the operation as type T, or nullptr if the cast is invalid.
     */
    template <class T> const T *as() const noexcept {
        return dynamic_cast<const T *>(this);
    }
};

/// Checks source/destination agreement and exclusive tensor writers before inference.
Result<void> validateInputPreprocessors(const std::span<Op *const> operations,
                                        const InferenceInputBinding &imageBinding,
                                        const size_t inputCount);

} // namespace opk::op
