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

#include "YoloeInstancePostprocessOp.h"
#include "YoloePreparedPrompt.h"
#include "algo/IoU.h"
#include "opk/ImageResize.h"
#include "opk/QueryPromptInputs.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>

namespace opk::python {
namespace {
constexpr size_t Side = 640;
constexpr size_t PrototypeSide = 160;
constexpr size_t Coefficients = 32;
constexpr size_t Anchors = 8400;
constexpr size_t MaxMaskBytes = size_t{64} * 1024 * 1024;
struct Candidate {
    size_t anchor;
    size_t group;
    float score;
    float left;
    float top;
    float right;
    float bottom;
};
// The shared IoU helper takes extents. Widen before subtracting opposite edges.
float candidateIoU(const Candidate &a, const Candidate &b) {
    return static_cast<float>(algo::computeIoU<double>(a.left,
                                                       a.top,
                                                       static_cast<double>(a.right) - a.left,
                                                       static_cast<double>(a.bottom) - a.top,
                                                       b.left,
                                                       b.top,
                                                       static_cast<double>(b.right) - b.left,
                                                       static_cast<double>(b.bottom) - b.top));
}
} // namespace

Result<void> YoloeInstancePostprocessOp::configure(const AttributeMap &attributes) {
    try {
        preparationInstance = attributes.getString("preparationInstance");
        inferenceInstance = attributes.getString("inferenceInstance");
        const double confidence = attributes.getDoubleOrDefault("confidenceThreshold", 0.25);
        const double iou = attributes.getDoubleOrDefault("iouThreshold", 0.7);
        const auto maximum = attributes.getIntOrDefault("maxDetections", 100);
        if (preparationInstance.empty() || inferenceInstance.empty() ||
            !std::isfinite(confidence) || !std::isfinite(iou) || confidence < 0 || confidence > 1 ||
            iou < 0 || iou > 1 || maximum < 1 || maximum > 100) {
            return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidOpChain,
                                            "Invalid query postprocessing binding or thresholds"));
        }
        confidenceThreshold = static_cast<float>(confidence);
        iouThreshold = static_cast<float>(iou);
        maxDetections = static_cast<size_t>(maximum);
        return {};
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidOpChain, error.what()));
    }
}

Result<void> YoloeInstancePostprocessOp::bind(const size_t index,
                                              const std::vector<op::Op *> &ops) {
    if (index == 0 || loopId != 0 || ops[index - 1]->loopId != 0 ||
        ops[index - 1]->instanceId != inferenceInstance ||
        !ops[index - 1]->as<op::OpInterfaceInference>()) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidOpChain,
                      "Query postprocessing requires adjacent matching inference"));
    }
    preparer = nullptr;
    for (size_t previous = 0; previous < index; ++previous) {
        if (ops[previous]->instanceId == preparationInstance) {
            preparer = ops[previous]->as<PreparedPromptProvider>();
        }
    }
    if (!preparer) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidOpChain,
                                        "Query postprocessor preparation provider is missing"));
    }
    return {};
}

std::vector<OutputCapability> YoloeInstancePostprocessOp::getProvidedOutputs() const {
    using namespace open_perception_kit::metadata;
    return {outputCapability<BoxDetectionsT>(),
            outputCapability<InstanceSegmentationMasksT>(),
            outputCapability<PromptAssociationT>()};
}

namespace {
Result<void> validateOutputs(const op::OpChainContext &context, const size_t groups) {
    const auto &prediction = context.inferenceOutputTensors[0];
    const auto &prototype = context.inferenceOutputTensors[1];
    if (groups == 0 || groups > MaxQueryPromptGroups || !prediction.isValid() ||
        !prototype.isValid() || prediction.getValueType() != Dtype::Float32 ||
        prototype.getValueType() != Dtype::Float32 ||
        !(prediction.getShape() ==
          Shape(1, static_cast<int>(4 + groups + Coefficients), static_cast<int>(Anchors))) ||
        !(prototype.getShape() == Shape(1, 32, 160, 160))) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::TensorError,
                      "Query segmentation output contract differs from qualified tensors"));
    }
    const auto &image = context.inferenceInfo.image;
    if (image.modelWidth != Side || image.modelHeight != Side || image.width == 0 ||
        image.height == 0 || image.width > MaxMaskBytes / image.height || image.frameId == 0 ||
        context.inferenceInfo.parentId != image.frameId || image.width != image.frameWidth ||
        image.height != image.frameHeight || image.cropX != 0 || image.cropY != 0 ||
        image.letterboxLeft + image.letterboxRight >= Side ||
        image.letterboxTop + image.letterboxBottom >= Side) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData,
                      "Query output requires bounded full-target letterbox geometry"));
    }
    return {};
}

Result<std::vector<Candidate>> decodeCandidates(const TensorView &prediction,
                                                const size_t groups,
                                                const float confidenceThreshold) {
    std::vector<Candidate> candidates;
    for (size_t anchor = 0; anchor < Anchors; ++anchor) {
        float score = 0;
        size_t group = 0;
        for (size_t category = 0; category < groups; ++category) {
            const float value = prediction.get((4 + category) * Anchors + anchor);
            if (!std::isfinite(value) || value < 0 || value > 1) {
                return tl::unexpected(
                    OPK_ERROR(ErrorFlag::InvalidData, "Query scores must be finite probabilities"));
            }
            if (value > score) {
                score = value;
                group = category;
            }
        }
        if (score <= confidenceThreshold) {
            continue;
        }
        const float x = prediction.get(anchor);
        const float y = prediction.get(Anchors + anchor);
        const float width = prediction.get(2 * Anchors + anchor);
        const float height = prediction.get(3 * Anchors + anchor);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) ||
            !std::isfinite(height) || width <= 0 || height <= 0) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidData, "Query boxes must have finite positive extents"));
        }
        const Candidate candidate{
            anchor, group, score, x - width / 2, y - height / 2, x + width / 2, y + height / 2};
        if (!std::isfinite(candidate.left) || !std::isfinite(candidate.top) ||
            !std::isfinite(candidate.right) || !std::isfinite(candidate.bottom)) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidData, "Derived query box edges overflow"));
        }
        candidates.push_back(candidate);
    }
    return candidates;
}

std::vector<Candidate> suppressCandidates(std::vector<Candidate> candidates,
                                          const float iouThreshold,
                                          const size_t maxDetections) {
    std::stable_sort(candidates.begin(),
                     candidates.end(),
                     [](const Candidate &a, const Candidate &b) { return a.score > b.score; });
    std::vector<Candidate> retained;
    for (const auto &candidate : candidates) {
        if (std::none_of(retained.begin(), retained.end(), [&](const Candidate &other) {
                return candidate.group == other.group &&
                       candidateIoU(candidate, other) > iouThreshold;
            })) {
            retained.push_back(candidate);
            if (retained.size() == maxDetections) {
                break;
            }
        }
    }
    return retained;
}

Result<std::vector<float>> readPrototypes(const TensorView &prototype) {
    std::vector<float> prototypes(Coefficients * PrototypeSide * PrototypeSide);
    for (size_t index = 0; index < prototypes.size(); ++index) {
        prototypes[index] = prototype.get(index);
        if (!std::isfinite(prototypes[index])) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidData, "Query prototypes must be finite"));
        }
    }
    return prototypes;
}

// Sample only output pixels whose bilinear footprint reaches an active prototype.
struct MaskAxis {
    size_t first;
    size_t end;
    size_t size;
    size_t padding;
    size_t active;

    LinearImageSample sample(const size_t pixel) const {
        const size_t canvas = padding + nearestImageSample(pixel, active, size);
        return linearImageSample(canvas, PrototypeSide, Side);
    }

    auto outputPixels() const {
        const auto pixels = std::views::iota(size_t{0}, size);
        const auto begin = std::ranges::partition_point(
            pixels, [this](const size_t pixel) { return sample(pixel).second < first; });
        const auto stop = std::ranges::partition_point(
            pixels, [this](const size_t pixel) { return sample(pixel).first < end; });
        return std::ranges::subrange(begin, stop);
    }
};

MaskAxis maskAxis(const float start,
                  const float finish,
                  const size_t size,
                  const size_t padding,
                  const size_t trailing) {
    const auto prototypeEdge = [](const float at) {
        constexpr float stride = static_cast<float>(Side) / PrototypeSide;
        return static_cast<size_t>(
            std::clamp(std::ceil(at / stride), 0.0F, static_cast<float>(PrototypeSide)));
    };
    return {prototypeEdge(start), prototypeEdge(finish), size, padding, Side - padding - trailing};
}

Result<Bitmap> reconstructMask(const Candidate &candidate,
                               const size_t groups,
                               const TensorView &prediction,
                               const std::vector<float> &prototypes,
                               const ImageInferenceMetadata &image) {
    // Crop on the prototype grid before interpolation to match detector mask decoding.
    std::array<float, Coefficients> coefficients{};
    for (size_t channel = 0; channel < Coefficients; ++channel) {
        coefficients[channel] = prediction.get((4 + groups + channel) * Anchors + candidate.anchor);
        if (!std::isfinite(coefficients[channel])) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidData, "Query mask coefficients must be finite"));
        }
    }
    const auto xs = maskAxis(
        candidate.left, candidate.right, image.width, image.letterboxLeft, image.letterboxRight);
    const auto ys = maskAxis(
        candidate.top, candidate.bottom, image.height, image.letterboxTop, image.letterboxBottom);
    Bitmap bitmap(Bitmap::Type::Uint8, image.width, image.height);
    if (xs.first == xs.end || ys.first == ys.end) {
        return bitmap;
    }
    std::vector<float> logits(PrototypeSide * PrototypeSide);
    for (size_t y = ys.first; y < ys.end; ++y) {
        for (size_t x = xs.first; x < xs.end; ++x) {
            float value = 0;
            for (size_t channel = 0; channel < Coefficients; ++channel) {
                value += coefficients[channel] *
                         prototypes[(channel * PrototypeSide + y) * PrototypeSide + x];
            }
            if (!std::isfinite(value)) {
                return tl::unexpected(
                    OPK_ERROR(ErrorFlag::InvalidData, "Reconstructed query mask is non-finite"));
            }
            logits[y * PrototypeSide + x] = value;
        }
    }
    const auto columns = xs.outputPixels();
    for (const size_t y : ys.outputPixels()) {
        const auto sy = ys.sample(y);
        for (const size_t x : columns) {
            bitmap.set8(x, y, interpolateImage(logits, PrototypeSide, xs.sample(x), sy) > 0.0F);
        }
    }
    return bitmap;
}
struct QueryResults {
    open_perception_kit::metadata::BoxDetectionsT boxes;
    open_perception_kit::metadata::InstanceSegmentationMasksT masks;
    open_perception_kit::metadata::PromptAssociationT association;

    Result<void> append(const Candidate &candidate,
                        const op::OpChainContext &context,
                        const YoloePreparedPrompt &prepared,
                        const std::vector<float> &prototypes);
};

Result<void> QueryResults::append(const Candidate &candidate,
                                  const op::OpChainContext &context,
                                  const YoloePreparedPrompt &prepared,
                                  const std::vector<float> &prototypes) {
    using namespace open_perception_kit::metadata;
    const auto &image = context.inferenceInfo.image;
    const float scale =
        std::min(static_cast<float>(Side) / image.width, static_cast<float>(Side) / image.height);
    const float left = std::clamp(
        (candidate.left - image.letterboxLeft) / scale, 0.0F, static_cast<float>(image.width));
    const float right = std::clamp(
        (candidate.right - image.letterboxLeft) / scale, 0.0F, static_cast<float>(image.width));
    const float top = std::clamp(
        (candidate.top - image.letterboxTop) / scale, 0.0F, static_cast<float>(image.height));
    const float bottom = std::clamp(
        (candidate.bottom - image.letterboxTop) / scale, 0.0F, static_cast<float>(image.height));
    if (left >= right || top >= bottom) {
        return {};
    }
    const auto bitmap = reconstructMask(
        candidate, prepared.groupIds.size(), context.inferenceOutputTensors[0], prototypes, image);
    if (!bitmap) {
        return tl::unexpected(bitmap.error());
    }
    auto box = std::make_unique<BoxDetectionT>();
    box->object = open_perception_kit::makeObjectMeta(0, context.inferenceInfo.parentId);
    box->box =
        open_perception_kit::makeImageBoundingBox(image, left, top, right - left, bottom - top);
    box->confidence = candidate.score;
    auto mask = std::make_unique<InstanceSegmentationMaskT>();
    mask->object = open_perception_kit::makeObjectMeta(0, context.inferenceInfo.parentId);
    mask->bitmap = open_perception_kit::makeBitmapData(*bitmap, image);
    mask->box = std::make_unique<BoundingBoxT>(*box->box);
    mask->confidence = candidate.score;
    if (!mask->bitmap) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, "Invalid query mask image space"));
    }
    for (const uint64_t objectId : {box->object->id, mask->object->id}) {
        auto match = std::make_unique<PromptObjectMatchT>();
        match->object_id = objectId;
        match->group_id = prepared.groupIds[candidate.group];
        association.matches.push_back(std::move(match));
    }
    boxes.detections.push_back(std::move(box));
    masks.masks.push_back(std::move(mask));
    return {};
}
} // namespace

Result<op::OpSignal> YoloeInstancePostprocessOp::process(op::OpChainContext &context) {
    using namespace open_perception_kit::metadata;
    if (!context.inferencePrompt) {
        return op::OpSignal::Continue;
    }
    const auto state = preparer->preparedFor(context.inferencePrompt, YoloePreparationContract);
    const auto prepared = std::dynamic_pointer_cast<const YoloePreparedPrompt>(state);
    if (!prepared || prepared->snapshot != context.inferencePrompt ||
        prepared->contract != YoloePreparationContract || !context.frameResults ||
        context.inferenceOutputTensorCount != 2) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData,
                      "Query results require matching successful inference and prepared mapping"));
    }
    const auto groups = prepared->groupIds.size();
    if (const auto valid = validateOutputs(context, groups); !valid) {
        return tl::unexpected(valid.error());
    }
    auto candidates =
        decodeCandidates(context.inferenceOutputTensors[0], groups, confidenceThreshold);
    if (!candidates) {
        return tl::unexpected(candidates.error());
    }
    const auto retained = suppressCandidates(std::move(*candidates), iouThreshold, maxDetections);
    const auto prototypes = readPrototypes(context.inferenceOutputTensors[1]);
    if (!prototypes) {
        return tl::unexpected(prototypes.error());
    }
    const auto producer = producerInfo(context.inferenceInfo.inferElementId,
                                       "YoloeInstancePostprocess",
                                       "opk-python-ops/YoloeInstancePostprocess");
    const auto layer =
        open_perception_kit::makeLayerInfo({.model = context.inferenceInfo.modelName,
                                            .inferElementId = context.inferenceInfo.inferElementId,
                                            .producer = &producer});
    QueryResults results;
    results.boxes.layer = std::make_unique<LayerInfoT>(*layer);
    results.masks.layer = std::make_unique<LayerInfoT>(*layer);
    results.association.layer = std::make_unique<LayerInfoT>(*layer);
    results.association.request =
        std::make_unique<RequestEnvelopeT>(context.inferencePrompt->copyRequest());
    results.association.session_id = context.inferencePrompt->sessionId;
    results.association.parent_id = context.inferenceInfo.parentId;
    try {
        const auto &image = context.inferenceInfo.image;
        const size_t maxMasks = MaxMaskBytes / (image.width * image.height);
        for (const auto &candidate : retained) {
            // Keep complete results in score order when the frame's mask budget fills.
            if (results.masks.masks.size() == maxMasks) {
                break;
            }
            if (const auto added = results.append(candidate, context, *prepared, *prototypes);
                !added) {
                return tl::unexpected(added.error());
            }
        }
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, error.what()));
    }
    // Publish the group mapping even when all detections were filtered out.
    context.frameResults->add(std::move(results.boxes));
    context.frameResults->add(std::move(results.masks));
    context.frameResults->add(std::move(results.association));
    return op::OpSignal::Continue;
}
} // namespace opk::python
