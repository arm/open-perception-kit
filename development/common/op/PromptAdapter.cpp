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

#include "op/PromptAdapter.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace opk {
PreparedPrompt::PreparedPrompt(std::shared_ptr<const PromptSnapshot> snapshot_,
                               const PreparationContract contract_)
    : snapshot(std::move(snapshot_)), contract(contract_) {}

namespace op {
namespace {
Result<void> validateInput(const PromptFormatSupport &consumer, const PromptSnapshot &snapshot) {
    auto valid = validatePromptSnapshot(snapshot);
    if (!valid) {
        return valid;
    }
    if (!snapshot.payload) {
        return {};
    }
    const auto *const destination = snapshot.destination();
    if (!destination || !consumer.acceptsPrompt(snapshot.payload->format(),
                                                destination->inference_instance,
                                                destination->source_name)) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData, "Prompt input Op rejects format or destination"));
    }
    return {};
}
} // namespace

PromptPrepareOp::PromptPrepareOp(std::unique_ptr<PromptPreparationAdapter> adapter_)
    : adapter(std::move(adapter_)) {
    if (!adapter) {
        throw std::invalid_argument("Prompt preparation requires an adapter");
    }
}

Result<void> PromptPrepareOp::configure(const AttributeMap &attributes) {
    cached.reset();
    peers.clear();
    const auto option =
        getCheckedAttribute(attributes, "skipIncompatibleFormats", &AttributeValue::isBool);
    if (!option) {
        return tl::unexpected(option.error());
    }
    skipIncompatibleFormats = option->value_or(false).asBool();
    auto configured = adapter->configure(attributes);
    if (!configured) {
        return configured;
    }
    const auto contract = adapter->preparationContract();
    if (contract.id.empty() || contract.version == 0 || adapter->maxPreparedBytes() == 0 ||
        adapter->maxPreparedBytes() >
            std::numeric_limits<size_t>::max() / PromptController::MaxRetainedRevisions) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData,
                      "Prompt preparation needs a stable contract and bounded storage"));
    }
    return {};
}

Result<void> PromptPrepareOp::bind(const size_t index, const std::vector<Op *> &ops) {
    peers.clear();
    const auto bound = adapter->bind(*this, index, ops);
    if (!bound) {
        cached.reset();
        return bound;
    }

    if (skipIncompatibleFormats) {
        for (const auto *const op : ops) {
            const auto *const preparer = op->as<PromptPrepareOp>();
            if (preparer && preparer != this && (!loopId || loopId != preparer->loopId)) {
                peers.push_back(preparer);
            }
        }
    }
    return bound;
}

Result<void> PromptPrepareOp::validatePromptEdit(const PromptSnapshot &snapshot) const {
    return adapter->validatePromptEdit(snapshot);
}

bool PromptPrepareOp::acceptsPrompt(const PromptFormat format,
                                    const std::string_view inference,
                                    const std::string_view source) const {
    return adapter->acceptsPrompt(format, inference, source);
}

std::span<const PromptConsumerCapability> PromptPrepareOp::promptCapabilities() const {
    return adapter->promptCapabilities();
}

PromptPreparationAdapter &PromptPrepareOp::preparationAdapter() {
    return *adapter;
}

const PromptPreparationAdapter &PromptPrepareOp::preparationAdapter() const {
    return *adapter;
}

std::shared_ptr<const PreparedPrompt>
PromptPrepareOp::preparedFor(const std::shared_ptr<const PromptSnapshot> &snapshot,
                             const PreparationContract contract) const {
    return cached && cached->snapshot == snapshot && cached->contract == contract ? cached
                                                                                  : nullptr;
}

Result<OpSignal> PromptPrepareOp::process(OpChainContext &context) {
    const auto action = beginPreparation(context);
    if (!action) {
        return tl::unexpected(action.error());
    }
    switch (*action) {
    case PreparationDecision::NoPrompt:
        return OpSignal::AbortChain;
    case PreparationDecision::RoutedToPeer:
        return loopId ? OpSignal::BreakLoop : OpSignal::Continue;
    case PreparationDecision::CacheHit:
        return OpSignal::Continue;
    case PreparationDecision::Prepare:
        break;
    }
    return finishPreparation(context);
}

bool PromptPrepareOp::routesToPeer(const PromptSnapshot &snapshot) const {
    if (peers.empty()) {
        return false;
    }
    const auto *const destination = snapshot.destination();
    const auto format = snapshot.payload->format();
    const auto acceptsAtDestination = [&](const PromptConsumerCapability &capability) {
        return adapter->acceptsPrompt(
            capability.format, destination->inference_instance, destination->source_name);
    };
    if (!std::ranges::any_of(adapter->promptCapabilities(), acceptsAtDestination)) {
        return false;
    }
    return std::ranges::any_of(peers, [&](const auto *const peer) {
        return peer->acceptsPrompt(
            format, destination->inference_instance, destination->source_name);
    });
}

Result<PromptPrepareOp::PreparationDecision>
PromptPrepareOp::beginPreparation(OpChainContext &context) {
    context.inputsReadyForPrompt.reset();
    if (!context.prompt) {
        cached.reset();
        return PreparationDecision::NoPrompt;
    }
    const auto valid = validatePromptSnapshot(*context.prompt);
    if (!valid) {
        cached.reset();
        return tl::unexpected(valid.error());
    }
    if (!context.prompt->payload) {
        cached.reset();
        return PreparationDecision::NoPrompt;
    }
    const auto *const destination = context.prompt->destination();
    if (!adapter->acceptsPrompt(context.prompt->payload->format(),
                                destination->inference_instance,
                                destination->source_name)) {
        if (routesToPeer(*context.prompt)) {
            return PreparationDecision::RoutedToPeer;
        }
        cached.reset();
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData, "Prompt adapter rejects format or destination"));
    }
    const auto contract = adapter->preparationContract();
    if (preparedFor(context.prompt, contract)) {
        return PreparationDecision::CacheHit;
    }
    cached.reset();
    return PreparationDecision::Prepare;
}

Result<OpSignal> PromptPrepareOp::finishPreparation(OpChainContext &context) {
    const auto contract = adapter->preparationContract();
    try {
        const auto prepared = adapter->prepare(context.prompt);
        if (!prepared) {
            return tl::unexpected(prepared.error());
        }
        if (!*prepared || (*prepared)->snapshot != context.prompt ||
            (*prepared)->contract != contract || contract.id.empty() || contract.version == 0 ||
            (*prepared)->ownedBytes() > adapter->maxPreparedBytes()) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidData,
                          "Prepared prompt violates snapshot, contract or byte bound"));
        }
        std::erase_if(retained, [](const auto &entry) { return entry.expired(); });
        size_t bytes = (*prepared)->ownedBytes();
        const size_t limit = adapter->maxPreparedBytes() * PromptController::MaxRetainedRevisions;
        for (const auto &entry : retained) {
            const auto owner = entry.lock();
            if (owner && (owner->ownedBytes() > limit - bytes)) {
                return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData,
                                                "Retained prepared prompt byte limit exceeded"));
            }
            if (owner) {
                bytes += owner->ownedBytes();
            }
        }
        if (retained.size() >= PromptController::MaxRetainedRevisions) {
            return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData,
                                            "Retained prepared prompt revision limit exceeded"));
        }
        retained.emplace_back(*prepared);
        cached = *prepared;
        return OpSignal::Continue;
    } catch (const std::exception &error) {
        context.inputsReadyForPrompt.reset();
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, error.what()));
    }
}

Result<OpSignal> PromptInputOp::process(OpChainContext &context) {
    context.inputsReadyForPrompt.reset();
    if (!context.prompt) {
        return OpSignal::AbortChain;
    }
    const auto valid = validateInput(*this, *context.prompt);
    if (!valid) {
        return tl::unexpected(valid.error());
    }
    if (!context.prompt->payload) {
        return OpSignal::AbortChain;
    }
    const auto snapshot = context.prompt;
    try {
        const auto written = writeInputs(context);
        context.inputsReadyForPrompt.reset();
        if (!written) {
            return tl::unexpected(written.error());
        }
        if (context.prompt != snapshot) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidData, "Prompt input Op changed invocation identity"));
        }
        context.inputsReadyForPrompt = snapshot;
        return OpSignal::Continue;
    } catch (const std::exception &error) {
        context.inputsReadyForPrompt.reset();
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, error.what()));
    }
}
} // namespace op
} // namespace opk
