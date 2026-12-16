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

#pragma once
#include "op/PromptAdapter.h"

namespace opk::python {
class YoloePromptPrepareOp final : public op::PromptPrepareOp,
                                   public op::OpInterfaceDescriptorFiles {
  public:
    YoloePromptPrepareOp();
    std::span<const std::string_view> descriptorFileAttributes() const override;
    size_t encoderBatchCount() const;
    Result<op::OpSignal> process(op::OpChainContext &context) override;
    Result<op::OpSignal> collect(op::OpChainContext &context);
};

class YoloePromptCollectOp final : public op::Op {
  public:
    Result<void> configure(const AttributeMap &attributes) override;
    Result<void> bind(const size_t index, const std::vector<op::Op *> &ops) override;
    Result<op::OpSignal> process(op::OpChainContext &context) override;

  private:
    YoloePromptPrepareOp *preparer = nullptr;
};

class YoloePromptPackOp final : public op::PromptInputOp, public PreparedPromptProvider {
  public:
    bool requiresFullFrameImage() const override {
        return true;
    }
    std::shared_ptr<const PreparedPrompt>
    preparedFor(const std::shared_ptr<const PromptSnapshot> &snapshot,
                const PreparationContract contract) const override;
    Result<void> configure(const AttributeMap &attributes) override;
    Result<void> bind(const size_t index, const std::vector<op::Op *> &ops) override;
    Result<void> validatePromptEdit(const PromptSnapshot &snapshot) const override;
    op::InferenceInputBinding getInputBinding() const override;
    bool acceptsPrompt(const PromptFormat format,
                       const std::string_view inferenceId,
                       const std::string_view source) const override;
    std::span<const op::PromptConsumerCapability> promptCapabilities() const override {
        return capabilities;
    }

  private:
    Result<void> writeInputs(op::OpChainContext &context) override;
    std::weak_ptr<const PreparedPrompt> packed;
    struct Route {
        PromptFormat format;
        const PreparedPromptProvider *provider;
        const op::PromptFormatSupport *support;
    };
    Result<void> bindProviders(const std::span<op::Op *const> candidates);
    std::vector<Route> routes;
    std::vector<op::PromptConsumerCapability> capabilities;
    std::vector<std::string> preparationInstances;
    std::string inferenceInstance;
    std::string sourceName;
    size_t tensorIndex = 1;
    const op::OpInterfaceInference *inference = nullptr;
    op::OpInterfaceResizableInput *resizable = nullptr;
    op::OpInterfaceSharedInput *shared = nullptr;
};
} // namespace opk::python
