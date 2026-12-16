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

#include "op/Op.h"
#include "perf/PerformanceMetrics.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

// Fixed image backend for controller/preprocessor pipeline tests; no model artifact needed.
class ImageInferenceOp final : public opk::op::Op, public opk::op::OpInterfaceInference {
    opk::Model model_;
    mutable std::array<float, size_t{8} * 8 * 3> input_{};
    std::optional<bool> expectedReset_;

  public:
    opk::Result<void> configure(const opk::AttributeMap &attributes) override {
        expectedReset_ = attributes.contains("expect-feedback-reset")
                             ? std::optional(attributes.getBool("expect-feedback-reset"))
                             : std::nullopt;
        opk::ModelInput input;
        input.dataKind = opk::DataKind::ImageRgbHwc;
        input.shape = opk::Shape(1, 8, 8, 3);
        model_.inputs = {input};
        return {};
    }
    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override {
        return {};
    }
    const opk::Model &getModel() const override {
        return model_;
    }
    uint8_t *getTensorDataAddress(size_t) const override {
        return reinterpret_cast<uint8_t *>(input_.data());
    }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override {
        OPK_PERF_SCOPE("test/Infer/image");
        if (expectedReset_ && context.imageFeedbackResetPending != *expectedReset_)
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidData, "Unexpected feedback reset"));
        context.imageFeedbackResetPending = false;
        context.inferenceOutputTensorCount = 0;
        return opk::op::OpSignal::Continue;
    }
};

class DelayOp;

struct DelayOpHandle {
    std::atomic<DelayOp *> instance{nullptr};
    std::atomic<unsigned int> references{1};
};

void releaseHandle(DelayOpHandle *handle) {
    if (handle->references.fetch_sub(1) == 1)
        delete handle;
}

// A 30 FPS frame has a roughly 33 ms budget. Sleeping for 50 ms makes one following
// frame become stale, exercising opkinfer's proactive skip policy without loading a model.
class DelayOp : public opk::op::Op,
                public opk::op::OpInterfacePostprocessor,
                public opk::op::OpInterfaceResultConsumer {
  public:
    ~DelayOp() override {
        if (handle_ != nullptr) {
            auto *instance = this;
            handle_->instance.compare_exchange_strong(instance, nullptr);
            releaseHandle(handle_);
        }
    }

    opk::Result<void> configure(const opk::AttributeMap &attributes) override {
        processError_ = attributes.getStringOrDefault("process-error", "");
        expectedInvalidation_ = attributes.contains("expect-invalidated")
                                    ? std::optional(attributes.getBool("expect-invalidated"))
                                    : std::nullopt;
        signal_ = attributes.getBoolOrDefault("abort-chain", false)  ? opk::op::OpSignal::AbortChain
                  : attributes.getBoolOrDefault("break-loop", false) ? opk::op::OpSignal::BreakLoop
                                                                     : opk::op::OpSignal::Continue;
        emitBox_ = attributes.getBoolOrDefault("emit-box", false);
        replaceTensors_ = attributes.getBoolOrDefault("replace-tensors-from-input", false);
        boxTensor_ = attributes.getBoolOrDefault("box-output-tensor", false);
        consumeCrop_ = attributes.getBoolOrDefault("consume-crop", false);
        provided_ = {attributes.getStringOrDefault("provided-payload-type", "")};
        required_ = {"input",
                     attributes.getStringOrDefault("required-payload-type", ""),
                     attributes.getStringOrDefault("required-producer", ""),
                     attributes.getStringOrDefault("source-op", "")};
        if (attributes.contains("control-handle")) {
            handle_ = reinterpret_cast<DelayOpHandle *>(
                static_cast<std::uintptr_t>(attributes.getInt("control-handle")));
            handle_->references.fetch_add(1);
            handle_->instance.store(this);
        }
        return {};
    }

    opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override {
        return {};
    }

    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &context) override {
        if (replaceTensors_) {
            const auto producer = context.inputProducerId(instanceId, required_);
            bool found = false;
            open_perception_kit::forEachBoxDetectionFromProducer(
                *context.frameResults, producer, [&](const auto &box) {
                    if (std::isfinite(box.confidence)) {
                        output_[0] = box.confidence;
                        output_[1] = 1.0f - output_[0];
                        found = true;
                    }
                });
            if (!found)
                return tl::unexpected(
                    OPK_ERROR(opk::ErrorFlag::InvalidData, "Missing writer input"));
            context.inferenceOutputTensorCount = 1;
            context.inferenceOutputTensors[0] = opk::TensorView(
                output_.data(), sizeof(output_), opk::Shape(1, 2), opk::Dtype::Float32, 1, 0);
            if (boxTensor_) {
                boxOutput_[4] = output_[0];
                context.inferenceOutputTensors[0] = opk::TensorView(boxOutput_.data(),
                                                                    sizeof(boxOutput_),
                                                                    opk::Shape(1, 1, 6),
                                                                    opk::Dtype::Float32,
                                                                    1,
                                                                    0);
            }
        }
        if (expectedInvalidation_ && context.inputsInvalidated != *expectedInvalidation_)
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidData, "Unexpected invalidation notification"));
        if (consumeCrop_) {
            if (context.inferenceImageCrops.empty())
                return opk::op::OpSignal::BreakLoop;
            context.inferenceImageCrops.pop_back();
            context.inferenceImageCropIds.pop_back();
        }
        if (!processError_.empty()) {
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, processError_));
        }
        {
            std::unique_lock lock(gateMutex_);
            if (blockNextProcess_) {
                blockNextProcess_ = false;
                processingBlocked_ = true;
                gateCondition_.notify_all();
                gateCondition_.wait(lock, [this] { return releaseProcessing_; });
                processingBlocked_ = false;
                releaseProcessing_ = false;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMilliseconds_.load()));
        if (emitBox_) {
            const auto producer =
                producerInfo(context.inferenceInfo.inferElementId, "fixture", "test/Delay");
            const auto frameId = context.videoFrameId("pipelineVideoFrame", producer);
            const auto *const frame = context.getVideoFrame("pipelineVideoFrame");
            const auto &image = context.inferenceInfo.image;
            const auto crop =
                image.frameId ? opk::PixelRect{image.cropX, image.cropY, image.width, image.height}
                              : opk::PixelRect{0, 0, frame->width(), frame->height()};
            open_perception_kit::metadata::BoxDetectionsT boxes;
            boxes.layer = open_perception_kit::makeLayerInfo({.producer = &producer});
            auto box = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
            box->object = open_perception_kit::makeObjectMeta();
            box->box = open_perception_kit::makeImageBoundingBox(
                {.width = crop.width,
                 .height = crop.height,
                 .frameId = frameId,
                 .frameWidth = static_cast<uint32_t>(frame->width()),
                 .frameHeight = static_cast<uint32_t>(frame->height()),
                 .cropX = crop.x,
                 .cropY = crop.y},
                .25f,
                .25f,
                .5f,
                .5f,
                true);
            box->confidence = .9f;
            boxes.detections.push_back(std::move(box));
            context.frameResults->add(std::move(boxes));
        }
        ++completedExecutions_;
        return signal_;
    }

    std::vector<opk::OutputCapability> getProvidedOutputs() const override {
        return provided_.payloadType.empty() ? std::vector<opk::OutputCapability>{}
                                             : std::vector<opk::OutputCapability>{provided_};
    }

    std::vector<opk::InputReference> getRequiredInputs() const override {
        return required_.payloadType.empty() ? std::vector<opk::InputReference>{}
                                             : std::vector<opk::InputReference>{required_};
    }

    void setDelay(std::uint64_t milliseconds) {
        delayMilliseconds_.store(milliseconds);
    }

    std::uint64_t completedExecutions() const {
        return completedExecutions_.load();
    }

    void blockNextProcess() {
        std::lock_guard lock(gateMutex_);
        blockNextProcess_ = true;
        processingBlocked_ = false;
        releaseProcessing_ = false;
    }

    bool waitUntilBlocked(std::uint64_t timeoutMilliseconds) {
        std::unique_lock lock(gateMutex_);
        return gateCondition_.wait_for(lock,
                                       std::chrono::milliseconds(timeoutMilliseconds),
                                       [this] { return processingBlocked_; });
    }

    void releaseProcess() {
        std::lock_guard lock(gateMutex_);
        releaseProcessing_ = true;
        gateCondition_.notify_all();
    }

  private:
    std::string processError_;
    std::optional<bool> expectedInvalidation_;
    opk::op::OpSignal signal_ = opk::op::OpSignal::Continue;
    bool emitBox_ = false;
    bool replaceTensors_ = false;
    bool boxTensor_ = false;
    std::array<float, 2> output_{};
    std::array<float, 6> boxOutput_{2, 2, 6, 6, .9f, 0};
    bool consumeCrop_ = false;
    opk::OutputCapability provided_;
    opk::InputReference required_;
    DelayOpHandle *handle_ = nullptr;
    std::atomic<std::uint64_t> delayMilliseconds_{50};
    std::atomic<std::uint64_t> completedExecutions_{0};
    std::mutex gateMutex_;
    std::condition_variable gateCondition_;
    bool blockNextProcess_ = false;
    bool processingBlocked_ = false;
    bool releaseProcessing_ = false;
};

class InputWriter final : public DelayOp, public opk::op::OpInterfaceInferenceInputPreprocessor {
  public:
    opk::op::InferenceInputBinding getInputBinding() const override {
        static constexpr std::array<size_t, 1> indices{0};
        return {"model", "pipelineVideoFrame", indices};
    }
};

DelayOp *getInstance(void *opaqueHandle) {
    if (opaqueHandle == nullptr)
        return nullptr;
    return static_cast<DelayOpHandle *>(opaqueHandle)->instance.load();
}

} // namespace

extern "C" void opk_delete_op_instance(void *instance) {
    std::unique_ptr<opk::op::Op> owner( // NOSONAR: adopt the instance returned by the plugin ABI.
        static_cast<opk::op::Op *>(instance));
}

extern "C" void *opk_create_op_instance(const char *opName) {
    if (opName != nullptr && std::strcmp(opName, "InputWriter") == 0)
        return std::make_unique<InputWriter>().release();
    if (opName != nullptr && std::strcmp(opName, "Inference") == 0)
        return std::make_unique<ImageInferenceOp>().release();
    if (opName == nullptr || std::strcmp(opName, "Delay") != 0)
        return nullptr;
    return std::make_unique<DelayOp>().release();
}

// Test-only controls used by qos_pipeline_test.py to make lifecycle races deterministic.
extern "C" void *opk_test_qos_delay_create_handle() {
    return new DelayOpHandle;
}

extern "C" void opk_test_qos_delay_destroy_handle(void *handle) {
    releaseHandle(static_cast<DelayOpHandle *>(handle));
}

extern "C" bool opk_test_qos_delay_set_milliseconds(void *handle, std::uint64_t milliseconds) {
    auto *instance = getInstance(handle);
    if (instance == nullptr)
        return false;
    instance->setDelay(milliseconds);
    return true;
}

extern "C" std::uint64_t opk_test_qos_delay_completed_executions(void *handle) {
    const auto *const instance = getInstance(handle);
    return instance ? instance->completedExecutions() : 0;
}

extern "C" bool opk_test_qos_delay_block_next_process(void *handle) {
    auto *instance = getInstance(handle);
    if (instance == nullptr)
        return false;
    instance->blockNextProcess();
    return true;
}

extern "C" bool opk_test_qos_delay_wait_until_blocked(void *handle,
                                                      std::uint64_t timeoutMilliseconds) {
    auto *instance = getInstance(handle);
    return instance != nullptr && instance->waitUntilBlocked(timeoutMilliseconds);
}

extern "C" bool opk_test_qos_delay_release_process(void *handle) {
    auto *instance = getInstance(handle);
    if (instance == nullptr)
        return false;
    instance->releaseProcess();
    return true;
}
