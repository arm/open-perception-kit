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

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <ostream>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "opk/AttributeMap.h"
#include "opk/FrameResults.h"
#include "opk/TensorParser.h"
#include "opk/TensorView.h"
#include "postproc/Yolo26InstanceSegmentationParser.h"

namespace {

using Masks = open_perception_kit::metadata::InstanceSegmentationMasksT;
constexpr std::uint64_t ParentId = 1000000U;
constexpr std::size_t DetectionRows = 300U;
constexpr std::size_t DetectionColumns = 38U;
constexpr std::size_t PrototypeChannels = 32U;
constexpr std::size_t PrototypeSize = 160U;
constexpr std::size_t PrototypePixels = PrototypeSize * PrototypeSize;
constexpr std::size_t ModelSize = 640U;

struct ParserFixture {
    std::vector<float> detections = std::vector<float>(DetectionRows * DetectionColumns, 0.0F);
    std::vector<float> prototypes = std::vector<float>(PrototypeChannels * PrototypePixels, 0.0F);
    opk::TensorView detectionTensor{detections.data(),
                                    detections.size() * sizeof(float),
                                    opk::Shape(1, 300, 38),
                                    opk::Dtype::Float32,
                                    1.0F,
                                    0.0F};
    opk::TensorView prototypeTensor{prototypes.data(),
                                    prototypes.size() * sizeof(float),
                                    opk::Shape(1, 32, 160, 160),
                                    opk::Dtype::Float32,
                                    1.0F,
                                    0.0F};
    opk::AttributeMap attributes;
    opk::TensorParser::Input input{attributes};
    open_perception_kit::FrameResults output;
    opk::stdop::postproc::Yolo26InstanceSegmentationParser parser;

    ParserFixture(std::size_t width = 640U,
                  std::size_t height = 640U,
                  std::size_t left = 0U,
                  std::size_t right = 0U,
                  std::size_t top = 0U,
                  std::size_t bottom = 0U) {
        input.tensors[0] = &detectionTensor;
        input.tensors[1] = &prototypeTensor;
        input.inferenceInfo.parentId = ParentId;
        input.inferenceInfo.modelName = "instance-regression";
        input.inferenceInfo.inferElementId = "segmentation-infer";
        input.inferenceInfo.image = {.width = width,
                                     .height = height,
                                     .modelWidth = 640U,
                                     .modelHeight = 640U,
                                     .letterboxLeft = left,
                                     .letterboxRight = right,
                                     .letterboxTop = top,
                                     .letterboxBottom = bottom,
                                     .frameId = ParentId,
                                     .frameWidth = static_cast<uint32_t>(width),
                                     .frameHeight = static_cast<uint32_t>(height)};
        input.producerInfo.instance_id = "segmentation-postprocess";
        input.producerInfo.component = "GenericPostprocess";
        input.producerInfo.implementation = "Yolo26InstanceSegmentationParser";

        open_perception_kit::metadata::FrameContextT context;
        context.video = std::make_unique<open_perception_kit::metadata::VideoFrameContextT>();
        context.video->object = open_perception_kit::makeObjectMeta(ParentId);
        context.video->original_width = width;
        context.video->original_height = height;
        output.add(std::move(context));
        detect(0U);
    }

    void detect(std::size_t row,
                float left = 0.0F,
                float top = 0.0F,
                float right = 640.0F,
                float bottom = 640.0F) {
        const auto base = row * DetectionColumns;
        detections[base] = left;
        detections[base + 1U] = top;
        detections[base + 2U] = right;
        detections[base + 3U] = bottom;
        detections[base + 4U] = 0.9F;
        detections[base + 5U] = 2.0F;
        detections[base + 6U] = 1.0F;
    }

    const Masks &masks() const {
        const auto payload = output.get<Masks>();
        if (!payload.has_value()) {
            throw std::runtime_error("missing InstanceSegmentationMasks payload");
        }
        return payload->value();
    }
};

struct GradientCase {
    std::size_t width;
    std::size_t height;
    std::size_t leadingPadding;
    std::size_t trailingPadding;
    bool horizontal;
    std::size_t firstForeground;
};

// GoogleTest's raw-byte fallback would read the struct's uninitialized padding.
std::ostream &operator<<(std::ostream &stream, const GradientCase &geometry) {
    return stream << "width=" << geometry.width << ", height=" << geometry.height
                  << ", leadingPadding=" << geometry.leadingPadding
                  << ", trailingPadding=" << geometry.trailingPadding
                  << ", horizontal=" << geometry.horizontal
                  << ", firstForeground=" << geometry.firstForeground;
}

class InstanceMaskGeometry : public testing::TestWithParam<GradientCase> {};

TEST_P(InstanceMaskGeometry, InvertsRecordedLetterboxTransform) {
    const auto geometry = GetParam();
    ParserFixture fixture(geometry.width,
                          geometry.height,
                          geometry.horizontal ? geometry.leadingPadding : 0U,
                          geometry.horizontal ? geometry.trailingPadding : 0U,
                          geometry.horizontal ? 0U : geometry.leadingPadding,
                          geometry.horizontal ? 0U : geometry.trailingPadding);
    for (std::size_t y = 0U; y < PrototypeSize; ++y) {
        for (std::size_t x = 0U; x < PrototypeSize; ++x) {
            fixture.prototypes[y * PrototypeSize + x] =
                static_cast<float>(geometry.horizontal ? x : y) - 100.0F;
        }
    }

    const auto parsed = fixture.parser.parse(fixture.input, fixture.output);
    ASSERT_TRUE(parsed.has_value()) << parsed.error().toString();
    ASSERT_EQ(fixture.output.count<Masks>(), 1U);
    ASSERT_EQ(fixture.masks().masks.size(), 1U);
    const auto &mask = *fixture.masks().masks.front();
    ASSERT_NE(mask.bitmap, nullptr);
    EXPECT_EQ(mask.bitmap->width, geometry.width);
    EXPECT_EQ(mask.bitmap->height, geometry.height);
    std::vector<std::uint8_t> expected(geometry.width * geometry.height);
    for (std::size_t y = 0U; y < geometry.height; ++y) {
        for (std::size_t x = 0U; x < geometry.width; ++x) {
            expected[y * geometry.width + x] =
                (geometry.horizontal ? x : y) >= geometry.firstForeground ? 1U : 0U;
        }
    }
    EXPECT_EQ(mask.bitmap->pixels, expected);
}

// Fixed boundaries come from the recorded preprocessing transform, independent of parser helpers.
INSTANTIATE_TEST_SUITE_P(RecordedPadding,
                         InstanceMaskGeometry,
                         testing::Values(GradientCase{1003U, 810U, 61U, 62U, false, 534U},
                                         GradientCase{810U, 1003U, 61U, 62U, true, 534U},
                                         GradientCase{640U, 640U, 0U, 0U, false, 402U},
                                         GradientCase{1003U, 1000U, 1U, 1U, false, 629U}));

TEST(Yolo26InstanceSegmentationParser, ClampsInterpolationAtPrototypeEdges) {
    ParserFixture fixture;
    std::fill_n(fixture.prototypes.begin(), PrototypePixels, -1.0F);
    std::fill_n(fixture.prototypes.begin(), PrototypeSize, 1.0F);
    std::fill_n(
        fixture.prototypes.begin() + (PrototypeSize - 1U) * PrototypeSize, PrototypeSize, 1.0F);
    const auto parsed = fixture.parser.parse(fixture.input, fixture.output);
    ASSERT_TRUE(parsed.has_value()) << parsed.error().toString();
    ASSERT_EQ(fixture.output.count<Masks>(), 1U);
    ASSERT_EQ(fixture.masks().masks.size(), 1U);
    std::vector<std::uint8_t> expected(ModelSize * ModelSize);
    std::fill_n(expected.begin(), 4U * ModelSize, 1U);
    std::fill_n(expected.begin() + (ModelSize - 4U) * ModelSize, 4U * ModelSize, 1U);
    ASSERT_NE(fixture.masks().masks.front()->bitmap, nullptr);
    EXPECT_EQ(fixture.masks().masks.front()->bitmap->pixels, expected);
}

TEST(Yolo26InstanceSegmentationParser, FractionalBoxClippingIsIndependentOfCandidateCount) {
    std::vector<std::uint8_t> firstBitmap;
    std::vector<std::uint8_t> expected(ModelSize * ModelSize);
    for (std::size_t y = 11U; y <= 20U; ++y) {
        for (std::size_t x = 11U; x <= 20U; ++x) {
            expected[y * ModelSize + x] = 1U;
        }
    }
    for (const std::size_t count : {1U, 49U, 50U}) {
        SCOPED_TRACE(count);
        ParserFixture fixture;
        std::fill_n(fixture.prototypes.begin(), PrototypePixels, 1.0F);
        for (std::size_t row = 0U; row < count; ++row) {
            fixture.detect(row, 10.25F, 10.25F, 20.25F, 20.25F);
        }
        const auto parsed = fixture.parser.parse(fixture.input, fixture.output);
        ASSERT_TRUE(parsed.has_value()) << parsed.error().toString();
        ASSERT_EQ(fixture.output.count<Masks>(), 1U);
        ASSERT_EQ(fixture.masks().masks.size(), count);
        const auto &mask = *fixture.masks().masks.front();
        ASSERT_NE(mask.bitmap, nullptr);
        ASSERT_NE(mask.box, nullptr);
        EXPECT_FLOAT_EQ(mask.box->x, 10.25F);
        EXPECT_FLOAT_EQ(mask.box->y, 10.25F);
        EXPECT_FLOAT_EQ(mask.box->width, 10.0F);
        EXPECT_FLOAT_EQ(mask.box->height, 10.0F);
        EXPECT_EQ(mask.bitmap->pixels, expected);
        if (firstBitmap.empty()) {
            firstBitmap = mask.bitmap->pixels;
        } else {
            EXPECT_EQ(mask.bitmap->pixels, firstBitmap);
        }
    }
}

TEST(Yolo26InstanceSegmentationParser, RejectsNonfinitePrototypeWithoutDetections) {
    ParserFixture fixture(4U, 3U);
    std::fill(fixture.detections.begin(), fixture.detections.end(), 0.0F);
    ASSERT_TRUE(fixture.parser.parse(fixture.input, fixture.output));
    ASSERT_TRUE(fixture.masks().masks.empty());
    const auto before = open_perception_kit::serialize(fixture.output);

    fixture.prototypes.back() = std::numeric_limits<float>::quiet_NaN();
    const auto result = fixture.parser.parse(fixture.input, fixture.output);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().flag, opk::ErrorFlag::InvalidData);
    EXPECT_EQ(open_perception_kit::serialize(fixture.output), before);
}

TEST(Yolo26InstanceSegmentationParser, SerializesMaskPixelsAndMetadata) {
    ParserFixture fixture(4U, 3U);
    constexpr auto channel = PrototypeChannels - 1U;
    fixture.detections[6U] = 0.0F;
    fixture.detections[6U + channel] = 1.0F;
    std::fill_n(fixture.prototypes.begin() + channel * PrototypePixels, PrototypePixels, 1.0F);

    const auto byteCount = fixture.prototypeTensor.getByteCount();
    constexpr std::uint8_t sentinel = 0xA5;
    std::vector<std::uint8_t> storage(byteCount + 1U);
    storage.front() = sentinel;
    std::memcpy(storage.data() + 1U, fixture.prototypes.data(), byteCount);
    fixture.prototypeTensor = {storage.data() + 1U,
                               byteCount,
                               fixture.prototypeTensor.getShape(),
                               opk::Dtype::Float32,
                               1.0F,
                               0.0F};
    const auto parsed = fixture.parser.parse(fixture.input, fixture.output);
    ASSERT_TRUE(parsed.has_value()) << parsed.error().toString();
    EXPECT_EQ(storage.front(), sentinel);
    EXPECT_EQ(std::memcmp(storage.data() + 1U, fixture.prototypes.data(), byteCount), 0);
    const auto packet = open_perception_kit::serialize(fixture.output);
    const open_perception_kit::FrameResults decoded{std::span<const std::uint8_t>(packet)};
    ASSERT_TRUE(decoded.valid()) << decoded.error();
    EXPECT_EQ(decoded.size(), 2U);
    ASSERT_EQ(decoded.count<open_perception_kit::metadata::FrameContextT>(), 1U);
    ASSERT_EQ(decoded.count<Masks>(), 1U);
    const auto payload = decoded.get<Masks>();
    if (!payload.has_value()) {
        ADD_FAILURE() << "missing InstanceSegmentationMasks payload";
        return;
    }
    const auto &masks = payload->value();
    ASSERT_NE(masks.layer, nullptr);
    EXPECT_EQ(masks.layer->label_family, "coco");
    EXPECT_EQ(masks.layer->model, fixture.input.inferenceInfo.modelName);
    EXPECT_EQ(masks.layer->infer_element_id, fixture.input.inferenceInfo.inferElementId);
    ASSERT_NE(masks.layer->producer, nullptr);
    EXPECT_EQ(masks.layer->producer->instance_id, fixture.input.producerInfo.instance_id);
    EXPECT_EQ(masks.layer->producer->component, fixture.input.producerInfo.component);
    EXPECT_EQ(masks.layer->producer->implementation, fixture.input.producerInfo.implementation);
    ASSERT_EQ(masks.masks.size(), 1U);
    const auto &mask = *masks.masks.front();
    ASSERT_NE(mask.object, nullptr);
    EXPECT_NE(mask.object->id, 0U);
    EXPECT_EQ(mask.object->parent_id, ParentId);
    EXPECT_EQ(mask.object->id, fixture.masks().masks.front()->object->id);
    EXPECT_EQ(mask.object->creation_ts_ns, fixture.masks().masks.front()->object->creation_ts_ns);
    const auto parent = decoded.get<open_perception_kit::metadata::FrameContextT>();
    if (!parent.has_value()) {
        ADD_FAILURE() << "missing FrameContext payload";
        return;
    }
    ASSERT_NE(parent->value().video, nullptr);
    ASSERT_NE(parent->value().video->object, nullptr);
    EXPECT_EQ(parent->value().video->object->id, mask.object->parent_id);
    EXPECT_EQ(parent->value().video->original_width, 4U);
    EXPECT_EQ(parent->value().video->original_height, 3U);
    EXPECT_EQ(mask.class_id, 2);
    ASSERT_TRUE(mask.confidence);
    EXPECT_FLOAT_EQ(mask.confidence.value_or(0.0F), 0.9F);
    EXPECT_TRUE(open_perception_kit::validMask(mask));
    EXPECT_EQ(mask.label_set, "opk:coco-80");
    ASSERT_NE(mask.box, nullptr);
    EXPECT_FLOAT_EQ(mask.box->x, 0.0F);
    EXPECT_FLOAT_EQ(mask.box->y, 0.0F);
    EXPECT_FLOAT_EQ(mask.box->width, 4.0F);
    EXPECT_FLOAT_EQ(mask.box->height, 3.0F);
    ASSERT_NE(mask.bitmap, nullptr);
    EXPECT_EQ(mask.bitmap->width, 4U);
    EXPECT_EQ(mask.bitmap->height, 3U);
    EXPECT_EQ(mask.bitmap->encoding, open_perception_kit::metadata::BitmapEncoding::Uint8);
    EXPECT_EQ(mask.bitmap->pixels, std::vector<std::uint8_t>(12U, 1U));
}

TEST(Yolo26InstanceSegmentationParser, RestoresMaskAndBoxWithinCropNotFullFrame) {
    ParserFixture fixture(4U, 3U);
    std::fill_n(fixture.prototypes.begin(), PrototypePixels, 1.0F);
    fixture.input.inferenceInfo.image.frameWidth = 19;
    fixture.input.inferenceInfo.image.frameHeight = 13;
    fixture.input.inferenceInfo.image.cropX = 5;
    fixture.input.inferenceInfo.image.cropY = 7;
    ASSERT_TRUE(fixture.parser.parse(fixture.input, fixture.output));
    const auto &mask = *fixture.masks().masks[0];
    EXPECT_TRUE(open_perception_kit::validMask(mask));
    EXPECT_EQ(mask.bitmap->pixels, std::vector<uint8_t>(12, 1));
    EXPECT_EQ(mask.bitmap->space->origin_x, 5);
    EXPECT_EQ(mask.bitmap->space->origin_y, 7);
    const auto box = open_perception_kit::projectBoundingBox(*mask.box, 19, 13);
    ASSERT_TRUE(box);
    EXPECT_EQ(*box, (std::array<double, 4>{5, 7, 4, 3}));
    fixture.input.inferenceInfo.image.cropX = 18;
    EXPECT_FALSE(fixture.parser.parse(fixture.input, fixture.output));
}

} // namespace
