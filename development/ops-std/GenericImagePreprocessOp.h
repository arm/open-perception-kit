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
#include "op/OpChainContext.h"
#include "opk/Model.h"
#include "opk/Result.h"
#include "opk/Types.h"

#include "preproc/GenericImageTensorBuilder.h"
#include <cstdint>

namespace opk::stdop {

/**
 * @brief Generic image preprocessing operation for tensor conversion.
 *
 * GenericImagePreprocessOp is an Op that extracts image data from the OpChainContext,
 * converts it to inference input tensor format, and prepares tensor addresses for the
 * downstream inference operation. It uses GenericImageTensorBuilder to dispatch format
 * conversions (e.g., BGRA8 HWC to RGB float32 CHW).
 *
 * **Configuration Attributes:**
 * - `inputImageSourceName`: Name of the media frame in OpChainContext.videoFrames
 * - `inputImageTensorIndex`: Index of the tensor in the inference model to populate
 *
 * **Typical Usage:**
 * 1. Upstream media input populates OpChainContext.videoFrames["pipelineVideoFrame"]
 * 2. This operation converts it to the model's input format
 * 3. Downstream inference operation uses the prepared tensor data
 */
class GenericImagePreprocessOp : public opk::op::Op,
                                 public opk::op::OpInterfaceImageInputPreprocessor {
  public:
    /**
     * @brief Constructs a generic image preprocessing operation.
     */
    GenericImagePreprocessOp();
    opk::op::InferenceInputBinding getImageInputBinding() const override;
    bool usesInferenceOutputs() const override {
        return false;
    }
    /**
     * @brief Destroys the preprocessing operation and releases resources.
     */
    virtual ~GenericImagePreprocessOp();

    /**
     * @brief Configures the operation with image source and tensor index.
     *
     * Reads attributes: inputImageSourceName, inputImageTensorIndex.
     *
     * @param attributes Configuration map from OpChainDescriptor.
     * @return Result indicating success or configuration error.
     */
    opk::Result<void> configure(const opk::AttributeMap &attributes) override;
    /**
     * @brief Executes preprocessing: maps a media video frame, converts format, prepares tensor
     * data.
     *
     * Reads image data from OpChainContext.videoFrames[inputImageSourceName],
     * converts to model input format using GenericImageTensorBuilder,
     * and stores tensor pointers for use by downstream inference.
     *
     * @param opChainContext Context containing input image and tensor setup.
     * @return Continue after preparing a crop, BreakLoop when no crops remain, or a
     * preprocessing error.
     */
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &opChainContext) override;
    /**
     * @brief Resolves the adjacent or explicitly named downstream inference operation.
     *
     * Resolves model and tensor metadata, then validates cooperating input-preprocessor
     * capabilities, source/target agreement and distinct tensor ownership for explicit binding.
     *
     * @param index Position of this operation in the OpChain.
     * @param ops Vector of all operations in the chain.
     * @return Result indicating success or binding error.
     */
    opk::Result<void> bind(const size_t index, const std::vector<opk::op::Op *> &ops) override;

    const std::string &inferenceInstance() const;
    size_t imageTensorIndex() const;
    const std::string &imageSourceName() const;

  private:
    opk::Result<opk::ImageOpDesc>
    destinationImageDescription(const opk::ModelInput &inputTensor,
                                const opk::PixelRect &destinationRect);

    bool bilinear = false;
    std::string inputImageSourceName;
    std::string inferenceInstanceId;
    size_t inputImageTensorIndex{opk::InvalidTensorIndex};

    opk::stdop::preproc::GenericImageTensorBuilder genericImageInputTensorBuilder;

    opk::Model upcomingInferenceModel;
    const opk::op::OpInterfaceInference *upcomingInference{nullptr};
    opk::op::OpInterfaceSharedInput *sharedInput{nullptr};
};

} // namespace opk::stdop
