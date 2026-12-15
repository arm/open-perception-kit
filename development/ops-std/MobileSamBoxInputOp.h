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

namespace opk::stdop {
/// Qualified MobileSAM box input, using the shared prompt invocation lifecycle.
class MobileSamBoxInputOp final : public op::PromptInputOp {
  public:
    bool requiresFullFrameImage() const override {
        return true;
    }
    op::InferenceInputBinding getInputBinding() const override;
    Result<void> configure(const AttributeMap &attributes) override;
    Result<void> bind(const size_t index, const std::vector<op::Op *> &ops) override;
    Result<void> validatePromptEdit(const PromptSnapshot &snapshot) const override;
    bool acceptsPrompt(const PromptFormat format,
                       const std::string_view inferenceInstance,
                       const std::string_view sourceName) const override;
    std::span<const op::PromptConsumerCapability> promptCapabilities() const override;

  private:
    Result<void> writeInputs(op::OpChainContext &context) override;
    std::string inferenceInstanceId;
    std::string inputImageSourceName;
    size_t modelWidth{0};
    size_t modelHeight{0};
    size_t inputBoxTensorIndex{InvalidTensorIndex};
    const op::OpInterfaceInference *inference{nullptr};
    op::OpInterfaceSharedInput *sharedInput{nullptr};
};
} // namespace opk::stdop
