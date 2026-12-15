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
#include <deque>
#include <vector>

namespace buffered_test {
class Pass : public opk::op::Op {
  public:
    size_t calls = 0;
    bool abort = false;
    opk::Result<void> configure(const opk::AttributeMap &) override { return {}; }
    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override { return {}; }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &) override {
        ++calls;
        return abort ? opk::op::OpSignal::AbortChain : opk::op::OpSignal::Continue;
    }
};

class Buffer : public Pass, public opk::op::OpInterfaceBufferedStage {
  public:
    std::deque<float> pending;
    bool finished = false;
    bool failDrain = false;
    bool invalidSignal = false;
    size_t drains = 0;
    float output = 0;
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override {
        ++calls;
        if (finished)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Input after finish"));
        const auto &tensor = context.inferenceOutputTensors[0];
        for (size_t i = 0; i < tensor.getCount(); ++i) pending.push_back(tensor.get(i));
        return opk::op::OpSignal::Continue;
    }
    bool hasReadyOutput() const override { return pending.size() >= 2 || (finished && !pending.empty()); }
    opk::Result<opk::op::OpSignal> drainOutput(opk::op::OpChainContext &context) override {
        if (failDrain)
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Test drain failure"));
        if (invalidSignal) return opk::op::OpSignal::AbortChain;
        output = pending.front();
        pending.pop_front();
        if (!pending.empty()) { output += pending.front(); pending.pop_front(); }
        ++drains;
        context.inferenceOutputTensorCount = 1;
        context.inferenceOutputTensors[0] = opk::TensorView(&output, sizeof(float), opk::Shape(1), opk::Dtype::Float32, 1, 0);
        context.audioFrontendFrameCount = drains;
        return opk::op::OpSignal::Continue;
    }
    void finishInput() override { finished = true; }
    void resetStream() override { pending.clear(); finished = false; drains = 0; }
};

class Sink : public Pass {
  public:
    std::vector<float> seen;
    std::vector<size_t> metadata;
    bool fail = false;
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override {
        ++calls;
        if (fail) return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, "Test sink failure"));
        seen.push_back(context.inferenceOutputTensors[0].get(0));
        metadata.push_back(context.audioFrontendFrameCount.value_or(0));
        context.inferenceOutputTensorCount = 0;
        context.audioFrontendFrameCount.reset();
        return opk::op::OpSignal::Continue;
    }
};
} // namespace buffered_test
