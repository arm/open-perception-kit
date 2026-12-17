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

#include "DebugOverlayRenderer.h"
#include "mediaio/PixelBufferVideoFrame.h"
#include "raster/BitmapFont.h"
#include "raster/SegmentationMask.h"
#include "raster/SurfacePainter.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "tracking_test_helpers.h"
#include <gtest/gtest.h>

namespace {

using opk::ImagePlaneDesc;
using opk::RawImagePixelFormat;
using opk::raster::BitmapFont;
using opk::raster::SurfacePainter;
using opk::raster::TextAnchor;

constexpr std::uint8_t Sentinel = 0xcd;

struct PlaneStorage {
    std::vector<std::uint8_t> bytes;
    std::uint32_t stride = 0;
    std::uint32_t rowBytes = 0;
    std::uint32_t height = 0;
};

struct SurfaceStorage {
    RawImagePixelFormat format = RawImagePixelFormat::Unknown;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::array<PlaneStorage, opk::MaxImagePlaneCount> storage;
    std::array<ImagePlaneDesc, opk::MaxImagePlaneCount> planes{};
    std::size_t planeCount = 0;
};

PlaneStorage makePlane(std::uint32_t rowBytes, std::uint32_t height, std::uint32_t padding = 3) {
    PlaneStorage plane;
    plane.rowBytes = rowBytes;
    plane.height = height;
    plane.stride = rowBytes + padding;
    plane.bytes.assign(static_cast<std::size_t>(plane.stride) * height, Sentinel);
    return plane;
}

SurfaceStorage makeSurface(RawImagePixelFormat format, std::uint32_t width, std::uint32_t height) {
    SurfaceStorage surface;
    surface.format = format;
    surface.width = width;
    surface.height = height;

    const std::uint32_t chromaWidth = (width + 1) / 2;
    const std::uint32_t chromaHeight = (height + 1) / 2;
    switch (format) {
    case RawImagePixelFormat::Bgra:
        surface.planeCount = 1;
        surface.storage[0] = makePlane(width * 4, height);
        break;
    case RawImagePixelFormat::Rgb:
        surface.planeCount = 1;
        surface.storage[0] = makePlane(width * 3, height);
        break;
    case RawImagePixelFormat::I420:
        surface.planeCount = 3;
        surface.storage[0] = makePlane(width, height);
        surface.storage[1] = makePlane(chromaWidth, chromaHeight);
        surface.storage[2] = makePlane(chromaWidth, chromaHeight);
        break;
    case RawImagePixelFormat::Nv12:
        surface.planeCount = 2;
        surface.storage[0] = makePlane(width, height);
        surface.storage[1] = makePlane(chromaWidth * 2, chromaHeight);
        break;
    case RawImagePixelFormat::Yuy2:
        surface.planeCount = 1;
        surface.storage[0] = makePlane(chromaWidth * 4, height);
        break;
    default:
        break;
    }

    for (std::size_t index = 0; index < surface.planeCount; ++index) {
        auto &plane = surface.storage[index];
        surface.planes[index] = {nullptr, plane.bytes.data(), plane.bytes.size(), plane.stride};
    }
    return surface;
}

std::span<ImagePlaneDesc> planeSpan(SurfaceStorage &surface) {
    return std::span<ImagePlaneDesc>(surface.planes.data(), surface.planeCount);
}

bool activeAreaChanged(const SurfaceStorage &surface) {
    for (std::size_t planeIndex = 0; planeIndex < surface.planeCount; ++planeIndex) {
        const auto &plane = surface.storage[planeIndex];
        for (std::uint32_t y = 0; y < plane.height; ++y) {
            const auto *row = plane.bytes.data() + static_cast<std::size_t>(y) * plane.stride;
            for (std::uint32_t x = 0; x < plane.rowBytes; ++x) {
                if (row[x] != Sentinel) {
                    return true;
                }
            }
        }
    }
    return false;
}

void expectPaddingUnchanged(const SurfaceStorage &surface) {
    for (std::size_t planeIndex = 0; planeIndex < surface.planeCount; ++planeIndex) {
        const auto &plane = surface.storage[planeIndex];
        for (std::uint32_t y = 0; y < plane.height; ++y) {
            const auto *row = plane.bytes.data() + static_cast<std::size_t>(y) * plane.stride;
            for (std::uint32_t x = plane.rowBytes; x < plane.stride; ++x) {
                EXPECT_EQ(row[x], Sentinel)
                    << "plane=" << planeIndex << " row=" << y << " padding=" << x;
            }
        }
    }
}

std::uint8_t *planeRow(SurfaceStorage &surface, std::size_t planeIndex, std::uint32_t y) {
    auto &plane = surface.storage[planeIndex];
    return plane.bytes.data() + static_cast<std::size_t>(y) * plane.stride;
}

const std::uint8_t *
planeRow(const SurfaceStorage &surface, std::size_t planeIndex, std::uint32_t y) {
    const auto &plane = surface.storage[planeIndex];
    return plane.bytes.data() + static_cast<std::size_t>(y) * plane.stride;
}

void fillActivePlane(SurfaceStorage &surface, std::size_t planeIndex, std::uint8_t value) {
    auto &plane = surface.storage[planeIndex];
    for (std::uint32_t y = 0; y < plane.height; ++y) {
        auto *row = planeRow(surface, planeIndex, y);
        std::fill(row, row + plane.rowBytes, value);
    }
}

std::uint8_t
blendForCoverage(std::uint8_t dst, std::uint8_t src, unsigned covered, unsigned total) {
    const auto alpha = static_cast<unsigned>((covered * 255U + total / 2U) / total);
    const auto invAlpha = 255U - alpha;
    return static_cast<std::uint8_t>(
        (static_cast<unsigned>(src) * alpha + static_cast<unsigned>(dst) * invAlpha + 127U) / 255U);
}

int changedBgraRowWidth(const SurfaceStorage &surface, std::uint32_t y) {
    const auto *row = planeRow(surface, 0U, y);
    int firstChanged = -1;
    int lastChanged = -1;
    for (std::uint32_t x = 0; x < surface.width; ++x) {
        const auto pixel = static_cast<std::size_t>(x) * 4U;
        if (row[pixel] == Sentinel && row[pixel + 1U] == Sentinel && row[pixel + 2U] == Sentinel &&
            row[pixel + 3U] == Sentinel) {
            continue;
        }

        if (firstChanged < 0) {
            firstChanged = static_cast<int>(x);
        }
        lastChanged = static_cast<int>(x);
    }

    return firstChanged < 0 ? 0 : lastChanged - firstChanged + 1;
}

std::array<ImagePlaneDesc, 1> readonlyPlanes(const SurfaceStorage &surface) {
    return {ImagePlaneDesc{
        surface.storage[0].bytes.data(),
        nullptr,
        surface.storage[0].bytes.size(),
        surface.storage[0].stride,
    }};
}

void setBgra(opk::Bitmap &bitmap,
             std::size_t x,
             std::size_t y,
             std::uint8_t b,
             std::uint8_t g,
             std::uint8_t r) {
    auto *data = bitmap.getMutableData();
    const auto index = (y * bitmap.getWidth() + x) * 4U;
    data[index + 0U] = b;
    data[index + 1U] = g;
    data[index + 2U] = r;
    data[index + 3U] = 255U;
}

opk::Bitmap makeBackgroundImage() {
    opk::Bitmap bitmap(opk::Bitmap::Type::Uint32, 2, 2);
    setBgra(bitmap, 0, 0, 16, 32, 48);
    setBgra(bitmap, 1, 0, 64, 80, 96);
    setBgra(bitmap, 0, 1, 112, 128, 144);
    setBgra(bitmap, 1, 1, 160, 176, 192);
    return bitmap;
}

std::unique_ptr<open_perception_kit::metadata::BitmapDataT> makeSegmentationMaskBitmap() {
    auto bitmap = std::make_unique<open_perception_kit::metadata::BitmapDataT>();
    bitmap->width = 2U;
    bitmap->height = 2U;
    bitmap->encoding = open_perception_kit::metadata::BitmapEncoding::Uint8;
    bitmap->space = open_perception_kit::makeImageSpace(
        {.width = 2, .height = 2, .frameId = 1, .frameWidth = 2, .frameHeight = 2});
    bitmap->pixels = {
        0U,
        96U,
        180U,
        255U,
    };
    return bitmap;
}

open_perception_kit::FrameResults
makeSegmentationFrameResults(const char *compositingMode = nullptr) {
    open_perception_kit::metadata::SegmentationMasksT payload;

    open_perception_kit::LayerInfoDescriptor layerDescriptor;
    if (compositingMode != nullptr) {
        layerDescriptor.compositingMode = compositingMode;
    }
    payload.layer = open_perception_kit::makeLayerInfo(layerDescriptor);

    auto mask = std::make_unique<open_perception_kit::metadata::SegmentationMaskT>();
    mask->bitmap = makeSegmentationMaskBitmap();
    mask->meaning = compositingMode && std::string_view(compositingMode) == "backgroundReplacement"
                        ? open_perception_kit::metadata::OpacityMeaning::BackgroundOpacity
                        : open_perception_kit::metadata::OpacityMeaning::RegionOpacity;
    payload.masks.push_back(std::move(mask));

    open_perception_kit::FrameResults frameResults;
    frameResults.add(std::move(payload));
    return frameResults;
}

open_perception_kit::FrameResults makeTrackTraceFrameResults() {
    open_perception_kit::metadata::TrackTracesT payload;

    auto trace = std::make_unique<open_perception_kit::metadata::TrackTraceT>();
    trace->identity = testTrackIdentity(3);
    trace->space = open_perception_kit::makeImageSpace(
        {.width = 80, .height = 48, .frameId = 1, .frameWidth = 80, .frameHeight = 48});

    auto first = std::make_unique<open_perception_kit::metadata::TrackTracePointT>();
    first->sample = testTrackingSample(1);
    first->x = 4.0f;
    first->y = 5.0f;
    trace->points.push_back(std::move(first));

    auto second = std::make_unique<open_perception_kit::metadata::TrackTracePointT>();
    second->sample = testTrackingSample(2);
    second->x = 36.0f;
    second->y = 18.0f;
    trace->points.push_back(std::move(second));

    auto third = std::make_unique<open_perception_kit::metadata::TrackTracePointT>();
    third->sample = testTrackingSample(3);
    third->x = 60.0f;
    third->y = 30.0f;
    trace->points.push_back(std::move(third));

    payload.traces.push_back(std::move(trace));

    open_perception_kit::FrameResults frameResults;
    frameResults.add(std::move(payload));
    return frameResults;
}

open_perception_kit::FrameResults makeGenericObjectFrameResults() {
    open_perception_kit::metadata::BoxDetectionsT payload;

    open_perception_kit::LayerInfoDescriptor layerDescriptor;
    payload.layer = open_perception_kit::makeLayerInfo(layerDescriptor);

    auto detection = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
    detection->object = open_perception_kit::makeObjectMeta(42U);
    detection->box = open_perception_kit::makeImageBoundingBox(
        {.width = 13, .height = 9, .frameId = 1, .frameWidth = 13, .frameHeight = 9},
        -3.4f,
        1.2f,
        10.8f,
        4.6f);
    detection->confidence = 0.8f;
    detection->class_id = 1;
    detection->text = "car";
    payload.detections.push_back(std::move(detection));

    open_perception_kit::FrameResults frameResults;
    frameResults.add(std::move(payload));
    return frameResults;
}

open_perception_kit::FrameResults makeHumanFaceAndGazeFrameResults(float yaw = 20.0f) {
    open_perception_kit::metadata::BoxDetectionsT facePayload;

    open_perception_kit::LayerInfoDescriptor faceLayerDescriptor;
    facePayload.layer = open_perception_kit::makeLayerInfo(faceLayerDescriptor);
    facePayload.layer->producer =
        open_perception_kit::makeProducerInfo("face-source", "fixture", "");

    auto face = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
    face->object = open_perception_kit::makeObjectMeta(7U);
    face->box = open_perception_kit::makeImageBoundingBox(
        {.width = 96, .height = 72, .frameId = 1, .frameWidth = 96, .frameHeight = 72},
        28.0f,
        18.0f,
        24.0f,
        24.0f);
    face->confidence = 0.9f;
    facePayload.detections.push_back(std::move(face));

    open_perception_kit::metadata::GazeMeasurementsT gazePayload;

    open_perception_kit::LayerInfoDescriptor gazeLayerDescriptor;
    gazePayload.layer = open_perception_kit::makeLayerInfo(gazeLayerDescriptor);

    auto gaze = std::make_unique<open_perception_kit::metadata::GazeMeasurementT>();
    gaze->object = open_perception_kit::makeObjectMeta(8U, 999U);
    gaze->subject_id = 7U;
    gaze->confidence = 0.95f;
    gaze->angles = std::make_unique<open_perception_kit::metadata::GazeAnglesT>();
    gaze->angles->yaw_degrees = yaw;
    gaze->angles->pitch_degrees = -10.0f;
    gazePayload.measurements.push_back(std::move(gaze));

    open_perception_kit::FrameResults frameResults;
    frameResults.add(std::move(facePayload));
    frameResults.add(std::move(gazePayload));
    return frameResults;
}

open_perception_kit::FrameResults
makeCameraContactFrameResults(const bool inContact = true,
                              const std::uint32_t modelClassIndex = 0) {
    open_perception_kit::metadata::BoxDetectionsT facePayload;

    open_perception_kit::LayerInfoDescriptor faceLayerDescriptor;
    facePayload.layer = open_perception_kit::makeLayerInfo(faceLayerDescriptor);
    facePayload.layer->producer =
        open_perception_kit::makeProducerInfo("face-source", "fixture", "");

    auto face = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
    face->object = open_perception_kit::makeObjectMeta(11U);
    face->box = open_perception_kit::makeImageBoundingBox(
        {.width = 128, .height = 96, .frameId = 1, .frameWidth = 128, .frameHeight = 96},
        34.0f,
        16.0f,
        60.0f,
        60.0f);
    face->confidence = 0.9f;
    facePayload.detections.push_back(std::move(face));

    open_perception_kit::metadata::CameraContactsT contactPayload;

    open_perception_kit::LayerInfoDescriptor contactLayerDescriptor;
    contactPayload.layer = open_perception_kit::makeLayerInfo(contactLayerDescriptor);

    auto classification = std::make_unique<open_perception_kit::metadata::CameraContactT>();
    classification->object = open_perception_kit::makeObjectMeta(12U, 999U);
    classification->subject_id = 11U;

    auto candidate = std::make_unique<open_perception_kit::metadata::CameraContactResultT>();
    candidate->confidence = 0.95f;
    candidate->model_class_index = modelClassIndex;
    candidate->in_contact = inContact;
    classification->result = std::move(candidate);
    contactPayload.contacts.push_back(std::move(classification));

    open_perception_kit::FrameResults frameResults;
    frameResults.add(std::move(facePayload));
    frameResults.add(std::move(contactPayload));
    return frameResults;
}

open_perception_kit::FrameResults makePersonClassificationFrameResults(const float yes = .9f,
                                                                       const float no = .1f) {
    open_perception_kit::metadata::PersonPresencesT payload;

    open_perception_kit::LayerInfoDescriptor layerDescriptor;
    const auto producer = open_perception_kit::makeProducerInfo(
        "presence/parser", "opk-std-ops/GenericPostprocess", "PersonClassificationParser");
    layerDescriptor.inferElementId = "presence";
    layerDescriptor.producer = producer.get();
    payload.layer = open_perception_kit::makeLayerInfo(layerDescriptor);

    auto presence = std::make_unique<open_perception_kit::metadata::PersonPresenceT>();
    presence->subject_id = 7U;
    presence->observed_image = open_perception_kit::makeImageSpace(
        {.width = 640, .height = 480, .frameId = 7, .frameWidth = 640, .frameHeight = 480});
    presence->object = open_perception_kit::makeObjectMeta(21U);
    presence->result = std::make_unique<open_perception_kit::metadata::PersonPresenceResultT>();
    presence->result->person_present = yes > no;
    presence->result->yes_score = yes;
    presence->result->no_score = no;
    payload.presences.push_back(std::move(presence));

    open_perception_kit::FrameResults frameResults;
    frameResults.add(std::move(payload));
    open_perception_kit::metadata::FrameContextT frame;
    frame.video = std::make_unique<open_perception_kit::metadata::VideoFrameContextT>();
    frame.video->object = open_perception_kit::makeObjectMeta(7U);
    frame.video->original_width = 640;
    frame.video->original_height = 480;
    frameResults.add(std::move(frame));
    open_perception_kit::metadata::InferenceRegionT region;
    const auto regionProducer = open_perception_kit::makeProducerInfo(
        "element-name", "gstreamer/opkinfer", "inference-region");
    region.layer = open_perception_kit::makeLayerInfo(
        {.inferElementId = "presence", .producer = regionProducer.get()});
    region.space = open_perception_kit::makeImageSpace(
        {.width = 640, .height = 480, .frameId = 7, .frameWidth = 640, .frameHeight = 480});
    region.explicitly_configured = false;
    frameResults.add(std::move(region));
    return frameResults;
}

std::unique_ptr<open_perception_kit::metadata::ClassificationCandidateT>
makeClassificationCandidate(const std::uint32_t classId, const char *text, float confidence) {
    auto candidate = std::make_unique<open_perception_kit::metadata::ClassificationCandidateT>();
    candidate->class_id = classId;
    candidate->text = text;
    candidate->confidence = confidence;
    return candidate;
}

open_perception_kit::FrameResults makePersonAndImageClassificationFrameResults() {
    open_perception_kit::metadata::ClassificationsT leftPayload;
    auto leftProducer = open_perception_kit::makeProducerInfo("left", "test", "cpp-classifier");
    open_perception_kit::LayerInfoDescriptor leftLayerDescriptor;
    leftLayerDescriptor.producer = leftProducer.get();
    leftPayload.layer = open_perception_kit::makeLayerInfo(leftLayerDescriptor);

    auto leftClassification = std::make_unique<open_perception_kit::metadata::ClassificationT>();
    leftClassification->kind = open_perception_kit::metadata::ClassificationKind::Categorical;
    leftClassification->label_set = "test:labels";
    leftClassification->candidates.push_back(makeClassificationCandidate(1, "car", 0.8f));
    leftPayload.classifications.push_back(std::move(leftClassification));

    open_perception_kit::metadata::ClassificationsT rightPayload;
    auto rightProducer = open_perception_kit::makeProducerInfo("right", "test", "python-script");
    open_perception_kit::LayerInfoDescriptor rightLayerDescriptor;
    rightLayerDescriptor.compositingMode = "bottomRight";
    rightLayerDescriptor.producer = rightProducer.get();
    rightPayload.layer = open_perception_kit::makeLayerInfo(rightLayerDescriptor);

    auto rightClassification = std::make_unique<open_perception_kit::metadata::ClassificationT>();
    rightClassification->kind = open_perception_kit::metadata::ClassificationKind::Categorical;
    rightClassification->label_set = "test:labels";
    rightClassification->candidates.push_back(makeClassificationCandidate(2, "street", 0.7f));
    rightPayload.classifications.push_back(std::move(rightClassification));

    auto frameResults = makePersonClassificationFrameResults();
    frameResults.add(std::move(leftPayload));
    frameResults.add(std::move(rightPayload));
    return frameResults;
}

open_perception_kit::FrameResults makePerformanceOverlayFrameResults(
    const std::vector<std::pair<std::string, double>> &timings = {{"OSD", 1.23}},
    const double fps = 60.0) {
    open_perception_kit::metadata::PerformanceMeasurementsT measurements;
    for (const auto &[name, meanMs] : timings) {
        auto timing = std::make_unique<open_perception_kit::metadata::ScopeTimingT>();
        timing->name = name;
        timing->mean_ms = meanMs;
        measurements.timings.push_back(std::move(timing));
    }
    measurements.frame_rate = std::make_unique<open_perception_kit::metadata::FrameRateT>();
    measurements.frame_rate->fps = fps;
    open_perception_kit::FrameResults frameResults;
    frameResults.add(std::move(measurements));
    return frameResults;
}

} // namespace

TEST(BitmapFontTest, RequiredGlyphsAreAvailable) {
    constexpr char required[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ "
                                "%!\"'-+,.?:;()[]{}=<>/\\_#*@|";

    for (const char character : required) {
        if (character == '\0') {
            break;
        }
        EXPECT_TRUE(BitmapFont::hasGlyph(character)) << character;
    }
    EXPECT_FALSE(BitmapFont::hasGlyph('~'));
    EXPECT_EQ(&BitmapFont::glyph('~'), &BitmapFont::glyph('?'));
}

TEST(SurfacePainterTest, RejectsInvalidAndReadOnlyPlanes) {
    auto surface = makeSurface(RawImagePixelFormat::Bgra, 8, 8);
    auto ro = readonlyPlanes(surface);
    SurfacePainter readonly(
        RawImagePixelFormat::Bgra, surface.width, surface.height, std::span<ImagePlaneDesc>(ro));
    EXPECT_FALSE(readonly.valid());
    readonly.drawRect(0, 0, 4, 4, opk::Colors::red);
    readonly.fillRect(0, 0, 4, 4, opk::Colors::lime);
    readonly.drawPoint(2, 2, opk::Colors::blue, 3);
    EXPECT_FALSE(activeAreaChanged(surface));

    SurfacePainter invalidFormat(
        RawImagePixelFormat::Unknown, surface.width, surface.height, planeSpan(surface));
    EXPECT_FALSE(invalidFormat.valid());
}

TEST(SurfacePainterTest, MeasuresTextWithoutSurface) {
    const auto oneScale = SurfacePainter::measureText("OK");
    EXPECT_EQ(oneScale.width, 17);
    EXPECT_EQ(oneScale.height, 12);

    const auto scaled = SurfacePainter::measureText("A+1", 2);
    EXPECT_EQ(scaled.width, 52);
    EXPECT_EQ(scaled.height, 24);

    const auto normalized = SurfacePainter::measureText("A", -2);
    EXPECT_EQ(normalized.width, 8);
    EXPECT_EQ(normalized.height, 12);

    const auto empty = SurfacePainter::measureText("", 3);
    EXPECT_EQ(empty.width, 0);
    EXPECT_EQ(empty.height, 0);
}

TEST(SurfacePainterTest, MeasuresUtf8TextAfterAsciiSimplification) {
    const auto unsupportedCodepoint = SurfacePainter::measureText("\xC3\xA9");
    EXPECT_EQ(unsupportedCodepoint.width, BitmapFont::GlyphWidth);
    EXPECT_EQ(unsupportedCodepoint.height, BitmapFont::GlyphHeight);

    const auto enDash = SurfacePainter::measureText("\xE2\x80\x93");
    EXPECT_EQ(enDash.width, BitmapFont::GlyphWidth);

    const auto ellipsis = SurfacePainter::measureText("\xE2\x80\xA6");
    EXPECT_EQ(ellipsis.width, BitmapFont::GlyphWidth * 3 + BitmapFont::GlyphGap * 2);

    const auto smartQuoted = SurfacePainter::measureText("\xE2\x80\x9Cok\xE2\x80\x9D");
    EXPECT_EQ(smartQuoted.width, BitmapFont::GlyphWidth * 4 + BitmapFont::GlyphGap * 3);

    const auto truncated = SurfacePainter::measureText(std::string_view("\xE2", 1));
    EXPECT_EQ(truncated.width, BitmapFont::GlyphWidth);
}

TEST(SurfacePainterTest, FillsRectsAndDrawsPointsInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };

    for (const auto format : formats) {
        auto surface = makeSurface(format, 13, 9);
        SurfacePainter painter(format, surface.width, surface.height, planeSpan(surface));
        ASSERT_TRUE(painter.valid()) << static_cast<int>(format);

        painter.fillRect(-3, -2, 8, 6, opk::Colors::red);
        painter.drawPoint(12, 8, opk::Colors::lime, 4);

        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, DrawsSegmentationMasksInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makeSegmentationFrameResults();

    for (const auto format : formats) {
        auto surface = makeSurface(format, 16, 12);

        opk::osd::DebugOverlayRequest request;
        request.surface.format = format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frameResults;

        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn)
            << static_cast<int>(format);
        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, ReplacesBackgroundFromSegmentationMasksInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makeSegmentationFrameResults("backgroundReplacement");
    const auto background = makeBackgroundImage();

    for (const auto format : formats) {
        auto surface = makeSurface(format, 16, 12);

        opk::osd::DebugOverlayRequest request;
        request.surface.format = format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frameResults;
        request.options.backgroundImage = &background;

        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn)
            << static_cast<int>(format);
        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(SegmentationMaskTest, BackgroundReplacementBlendsSharedYuvChromaForMixedBlocks) {
    constexpr std::uint8_t InitialY = 80U;
    constexpr std::uint8_t InitialU = 33U;
    constexpr std::uint8_t InitialV = 44U;
    constexpr std::uint8_t ReplacementY = 16U;
    constexpr std::uint8_t ReplacementU = 128U;
    constexpr std::uint8_t ReplacementV = 128U;
    constexpr auto QuarterBlock = 1U;
    constexpr auto HalfPair = 1U;
    constexpr std::array formats{
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };

    for (const auto format : formats) {
        const auto height = format == RawImagePixelFormat::Yuy2 ? 1U : 2U;
        auto surface = makeSurface(format, 4U, height);
        fillActivePlane(surface, 0U, InitialY);
        if (format == RawImagePixelFormat::I420) {
            fillActivePlane(surface, 1U, InitialU);
            fillActivePlane(surface, 2U, InitialV);
        } else if (format == RawImagePixelFormat::Nv12) {
            for (std::uint32_t y = 0; y < surface.storage[1].height; ++y) {
                auto *row = planeRow(surface, 1U, y);
                for (std::uint32_t x = 0; x < surface.storage[1].rowBytes; x += 2U) {
                    row[x] = InitialU;
                    row[x + 1U] = InitialV;
                }
            }
        } else {
            auto *row = planeRow(surface, 0U, 0U);
            for (std::uint32_t x = 0; x < surface.storage[0].rowBytes; x += 4U) {
                row[x] = InitialY;
                row[x + 1U] = InitialU;
                row[x + 2U] = InitialY;
                row[x + 3U] = InitialV;
            }
        }

        const std::vector<std::uint8_t> maskPixels =
            format == RawImagePixelFormat::Yuy2 ? std::vector<std::uint8_t>{255U, 0U, 255U, 255U}
                                                : std::vector<std::uint8_t>{
                                                      255U,
                                                      0U,
                                                      255U,
                                                      255U,
                                                      0U,
                                                      0U,
                                                      255U,
                                                      255U,
                                                  };
        const opk::raster::MaskView mask{
            maskPixels.data(),
            maskPixels.size(),
            4U,
            height,
        };
        const opk::raster::ImageSurfaceView surfaceView{
            format,
            surface.width,
            surface.height,
            planeSpan(surface),
        };
        opk::raster::BackgroundReplacementOptions options;
        options.threshold = 150U;
        options.fallbackColor = opk::colorFromRgbBytes(0U, 0U, 0U);

        ASSERT_TRUE(opk::raster::replaceBackgroundFromMask(surfaceView, mask, options))
            << static_cast<int>(format);

        if (format == RawImagePixelFormat::Yuy2) {
            const auto *row = planeRow(surface, 0U, 0U);
            EXPECT_EQ(row[0], ReplacementY);
            EXPECT_EQ(row[1], blendForCoverage(InitialU, ReplacementU, HalfPair, 2U));
            EXPECT_EQ(row[2], InitialY);
            EXPECT_EQ(row[3], blendForCoverage(InitialV, ReplacementV, HalfPair, 2U));
            EXPECT_EQ(row[4], ReplacementY);
            EXPECT_EQ(row[5], ReplacementU);
            EXPECT_EQ(row[6], ReplacementY);
            EXPECT_EQ(row[7], ReplacementV);
        } else {
            const auto *y0 = planeRow(surface, 0U, 0U);
            const auto *y1 = planeRow(surface, 0U, 1U);
            EXPECT_EQ(y0[0], ReplacementY) << static_cast<int>(format);
            EXPECT_EQ(y0[1], InitialY) << static_cast<int>(format);
            EXPECT_EQ(y0[2], ReplacementY) << static_cast<int>(format);
            EXPECT_EQ(y0[3], ReplacementY) << static_cast<int>(format);
            EXPECT_EQ(y1[0], InitialY) << static_cast<int>(format);
            EXPECT_EQ(y1[1], InitialY) << static_cast<int>(format);
            EXPECT_EQ(y1[2], ReplacementY) << static_cast<int>(format);
            EXPECT_EQ(y1[3], ReplacementY) << static_cast<int>(format);
            if (format == RawImagePixelFormat::I420) {
                const auto *u = planeRow(surface, 1U, 0U);
                const auto *v = planeRow(surface, 2U, 0U);
                EXPECT_EQ(u[0], blendForCoverage(InitialU, ReplacementU, QuarterBlock, 4U));
                EXPECT_EQ(v[0], blendForCoverage(InitialV, ReplacementV, QuarterBlock, 4U));
                EXPECT_EQ(u[1], ReplacementU);
                EXPECT_EQ(v[1], ReplacementV);
            } else {
                const auto *uv = planeRow(surface, 1U, 0U);
                EXPECT_EQ(uv[0], blendForCoverage(InitialU, ReplacementU, QuarterBlock, 4U));
                EXPECT_EQ(uv[1], blendForCoverage(InitialV, ReplacementV, QuarterBlock, 4U));
                EXPECT_EQ(uv[2], ReplacementU);
                EXPECT_EQ(uv[3], ReplacementV);
            }
        }
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, DrawsTrackTracesInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makeTrackTraceFrameResults();

    for (const auto format : formats) {
        auto surface = makeSurface(format, 80, 48);

        opk::osd::DebugOverlayRequest request;
        request.surface.format = format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frameResults;

        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn)
            << static_cast<int>(format);
        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, DrawsGenericObjectLabelledBoxesInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makeGenericObjectFrameResults();

    for (const auto format : formats) {
        auto surface = makeSurface(format, 13, 9);

        opk::osd::DebugOverlayRequest request;
        request.surface.format = format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frameResults;

        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn)
            << static_cast<int>(format);
        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, PerformanceLabelsAreOptionalPresentationMetadata) {
    open_perception_kit::metadata::PerformanceMeasurementsT payload;
    auto identified = std::make_unique<open_perception_kit::metadata::ScopeTimingT>();
    identified->scope_id = "inference";
    identified->mean_ms = 10;
    identified->p95_ms = 20;
    payload.timings.push_back(std::move(identified));
    auto unnamed = std::make_unique<open_perception_kit::metadata::ScopeTimingT>();
    unnamed->p95_ms = 0;
    payload.timings.push_back(std::move(unnamed));
    const auto rows = open_perception_kit::formatPerformanceRows(payload);
    ASSERT_EQ(rows.size(), 2U);
    EXPECT_EQ(rows[0].first, "inference");
    EXPECT_NE(rows[0].second.find("10.00ms"), std::string::npos);
    EXPECT_EQ(rows[1].first, "Unnamed scope");
    EXPECT_NE(rows[1].second.find("p95: 0.00ms"), std::string::npos);
}

TEST(DebugOverlayRendererTest, DrawsHumanFaceCirclesAndGazeVectorsInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makeHumanFaceAndGazeFrameResults();

    for (const auto format : formats) {
        auto surface = makeSurface(format, 96, 72);

        opk::osd::DebugOverlayRequest request;
        request.surface.format = format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frameResults;
        request.options.circleProducers = {"face-source"};

        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn)
            << static_cast<int>(format);
        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, GazeVectorDoesNotReverseAcrossNinetyDegrees) {
    auto before = makeSurface(RawImagePixelFormat::Bgra, 96, 72);
    auto after = makeSurface(RawImagePixelFormat::Bgra, 96, 72);
    const auto beforeResults = makeHumanFaceAndGazeFrameResults(88.0f);
    const auto afterResults = makeHumanFaceAndGazeFrameResults(92.0f);

    opk::osd::DebugOverlayRequest beforeRequest;
    beforeRequest.surface = {before.format, before.width, before.height, planeSpan(before)};
    beforeRequest.frameResults = &beforeResults;
    opk::osd::DebugOverlayRequest afterRequest;
    afterRequest.surface = {after.format, after.width, after.height, planeSpan(after)};
    afterRequest.frameResults = &afterResults;

    ASSERT_EQ(opk::osd::drawDebugOverlay(beforeRequest), opk::osd::DebugOverlayStatus::Drawn);
    ASSERT_EQ(opk::osd::drawDebugOverlay(afterRequest), opk::osd::DebugOverlayStatus::Drawn);
    EXPECT_EQ(before.storage[0].bytes, after.storage[0].bytes);
}

TEST(DebugOverlayRendererTest, DrawsCameraContactMarkersInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makeCameraContactFrameResults();

    for (const auto format : formats) {
        auto surface = makeSurface(format, 128, 96);

        opk::osd::DebugOverlayRequest request;
        request.surface.format = format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frameResults;

        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn)
            << static_cast<int>(format);
        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, GazeUsesUniqueBoxOrTrackSubjectsAndRejectsUnavailableMeasurements) {
    const auto base = makeHumanFaceAndGazeFrameResults();
    for (int variant = 0; variant < 15; ++variant) {
        open_perception_kit::metadata::BoxDetectionsT boxes;
        open_perception_kit::metadata::GazeMeasurementsT gazes;
        base.for_each<open_perception_kit::metadata::BoxDetectionsT>(
            [&](const auto &p) { boxes = p; });
        base.for_each<open_perception_kit::metadata::GazeMeasurementsT>(
            [&](const auto &p) { gazes = p; });
        auto &gaze = *gazes.measurements[0];
        gaze.object->parent_id = 7; // A derivation parent must not rescue a missing subject.
        if (variant == 2 || variant == 3) {
            boxes.detections.push_back(
                std::make_unique<open_perception_kit::metadata::BoxDetectionT>(
                    *boxes.detections[0]));
            if (variant == 3)
                boxes.detections.back()->box.reset();
        }
        if (variant == 4)
            gaze.subject_id = 999U;
        if (variant == 5)
            gaze.subject_id = flatbuffers::nullopt;
        if (variant == 6)
            gaze.angles.reset();
        if (variant == 7)
            gaze.angles->yaw_degrees = std::numeric_limits<float>::quiet_NaN();
        if (variant == 8)
            boxes.detections[0]->box->space.reset();
        if (variant == 9)
            gaze.subject_id = 0U;
        if (variant == 10)
            gaze.confidence = flatbuffers::nullopt;
        if (variant == 11)
            gaze.confidence = std::numeric_limits<float>::quiet_NaN();
        if (variant == 12)
            gaze.confidence = 0.0f;
        if (variant >= 13)
            gaze.angles->yaw_degrees = gaze.angles->pitch_degrees = variant == 13 ? 0.0f : 360.0f;
        open_perception_kit::FrameResults results;
        if (variant == 1) {
            open_perception_kit::metadata::ObjectTracksT tracks;
            auto track = std::make_unique<open_perception_kit::metadata::ObjectTrackT>();
            track->object = std::move(boxes.detections[0]->object);
            track->box = std::move(boxes.detections[0]->box);
            track->identity = testTrackIdentity(999);
            track->sample = testTrackingSample(1);
            tracks.tracks.push_back(std::move(track));
            results.add(std::move(tracks));
        } else {
            results.add(std::move(boxes));
        }
        results.add(std::move(gazes));
        auto surface = makeSurface(RawImagePixelFormat::Bgra, 96, 72);
        opk::osd::DebugOverlayRequest request;
        request.surface.format = surface.format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &results;
        request.options.boxProducers.emplace();
        ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
        EXPECT_EQ(activeAreaChanged(surface),
                  variant == 0 || variant == 1 || variant == 10 || variant == 12)
            << variant;
    }
}

TEST(DebugOverlayRendererTest, DrawsPersonClassificationInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makePersonClassificationFrameResults();

    for (const auto format : formats) {
        auto surface = makeSurface(format, 240, 160);

        opk::osd::DebugOverlayRequest request;
        request.surface.format = format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frameResults;

        request.renderTimeMs = 1800U;
        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
        EXPECT_FALSE(activeAreaChanged(surface)) << static_cast<int>(format);
        request.renderTimeMs = 1799U;
        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn)
            << static_cast<int>(format);
        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, PersonPresenceUsesExplicitCoverageNotRegionProvenance) {
    using namespace open_perception_kit::metadata;
    const auto base = makePersonClassificationFrameResults(.1f, .9f);
    for (int variant = 0; variant < 15; ++variant) {
        SCOPED_TRACE(variant);
        PersonPresencesT presences;
        FrameContextT frame;
        InferenceRegionT region;
        base.for_each<PersonPresencesT>([&](const auto &p) { presences = p; });
        base.for_each<FrameContextT>([&](const auto &p) { frame = p; });
        base.for_each<InferenceRegionT>([&](const auto &p) { region = p; });
        region.space = open_perception_kit::makeImageSpace({.width = 200,
                                                            .height = 120,
                                                            .frameId = 7,
                                                            .frameWidth = 640,
                                                            .frameHeight = 480,
                                                            .cropX = 20,
                                                            .cropY = 40});
        region.explicitly_configured = true;
        auto &observed = presences.presences[0]->observed_image;
        observed = std::make_unique<ImageSpaceT>(*region.space);
        // A person outside the analyzed ROI must not turn NON-PERSON into a
        // whole-frame claim. Hide box decorations to isolate verdict pixels.
        BoxDetectionsT boxes;
        auto person = std::make_unique<BoxDetectionT>();
        person->object = open_perception_kit::makeObjectMeta(88U);
        person->text = "person";
        person->box = open_perception_kit::makeBoundingBox(400, 100, 100, 200);
        person->box->space = open_perception_kit::makeImageSpace(
            {.width = 640, .height = 480, .frameId = 7, .frameWidth = 640, .frameHeight = 480});
        boxes.detections.push_back(std::move(person));
        if (variant == 1) {
            region.space = std::make_unique<ImageSpaceT>(*boxes.detections[0]->box->space);
            region.explicitly_configured = false;
            observed = std::make_unique<ImageSpaceT>(*region.space);
        }
        if (variant == 2) {
            presences.presences[0]->subject_id = 88U;
            presences.layer->infer_element_id.clear(); // Ordinary, non-inference box verdict.
            observed->origin_x = 400;
            observed->origin_y = 100;
            observed->extent_width = 100;
            observed->extent_height = 200;
        }
        if (variant == 3)
            observed->frame_id = 99; // Retained source frame is optional for coverage.
        if (variant == 4)
            region.layer->infer_element_id = "other";
        if (variant == 5)
            observed.reset();
        if (variant == 6)
            observed->origin_x = -.5;
        if (variant == 7)
            observed->width = 641;
        if (variant == 8)
            observed->extent_width = 0;
        if (variant == 9)
            presences.layer->producer->instance_id = "other/parser";
        if (variant == 10)
            presences.presences[0]->subject_id = flatbuffers::nullopt;
        if (variant == 14) {
            // A pre-controller result can assess the whole frame even though its
            // element's configured ROI and producer namespace match a later crop.
            observed->origin_x = observed->origin_y = 0;
            observed->extent_width = 640;
            observed->extent_height = 480;
        }
        open_perception_kit::FrameResults results;
        results.add(frame);
        if (variant == 11)
            results.add(frame);
        if (variant == 12)
            results.add(region);
        if (variant == 13) {
            auto duplicate = region;
            duplicate.layer->infer_element_id = "different-description";
            results.add(std::move(duplicate));
        }
        results.add(std::move(region));
        results.add(std::move(presences));
        results.add(std::move(boxes));
        auto surface = makeSurface(RawImagePixelFormat::Bgra, 640, 480);
        opk::osd::DebugOverlayRequest request;
        request.surface = {.format = surface.format,
                           .width = surface.width,
                           .height = surface.height,
                           .planes = planeSpan(surface)};
        request.frameResults = &results;
        request.options.boxProducers.emplace();
        request.renderTimeMs = 799U;
        ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
        EXPECT_EQ(activeAreaChanged(surface),
                  variant <= 4 || variant == 9 || variant == 10 || variant >= 12);
        if (variant == 14) {
            EXPECT_NE(planeRow(surface, 0, 240)[size_t{320} * 4], Sentinel);
            EXPECT_EQ(planeRow(surface, 0, 40)[size_t{20} * 4], Sentinel);
        }
        if (variant == 0 || variant == 2) {
            const int left = variant == 0 ? 20 : 400, top = variant == 0 ? 40 : 100;
            const int right = variant == 0 ? 220 : 500, bottom = variant == 0 ? 160 : 300;
            for (int y = 0; y < 480; ++y) {
                for (int x = 0; x < 640; ++x) {
                    if (x < left || x >= right || y < top || y >= bottom) {
                        EXPECT_EQ(planeRow(surface, 0, y)[static_cast<size_t>(x) * 4], Sentinel);
                    }
                }
            }
        }
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, CascadePersonPresenceKeepsActualObservedImageIndependentOfSubject) {
    using namespace open_perception_kit::metadata;
    const auto base = makePersonClassificationFrameResults(.1f, .9f);
    for (int variant = 0; variant < 18; ++variant) {
        SCOPED_TRACE(variant);
        ScopedPersonPresencesT presences;
        FrameContextT frame;
        InferenceRegionT region;
        base.for_each<PersonPresencesT>([&](const auto &p) {
            PersonPresencesT copy = p;
            presences.layer = std::move(copy.layer);
            presences.presences = std::move(copy.presences);
        });
        base.for_each<FrameContextT>([&](const auto &p) { frame = p; });
        base.for_each<InferenceRegionT>([&](const auto &p) { region = p; });
        presences.presences[0]->subject_id = 88;
        region.explicitly_configured = true;
        region.space->origin_x = region.space->origin_y = 100;
        region.space->extent_width = 100;
        region.space->extent_height = 200;
        auto &observed = presences.presences[0]->observed_image;
        observed = std::make_unique<ImageSpaceT>(*region.space);
        if (variant == 17) {
            observed->origin_x = observed->origin_y = 100.25;
            observed->extent_width = 99.5;
            observed->extent_height = 199.5;
        }
        BoxDetectionsT boxes;
        auto person = std::make_unique<BoxDetectionT>();
        person->object = open_perception_kit::makeObjectMeta(88);
        // The upstream element owns a different frame ID and resolution.
        person->box = open_perception_kit::makeBoundingBox(200, 200, 800, 400);
        person->box->space = open_perception_kit::makeImageSpace(
            {.width = 1280, .height = 960, .frameId = 8, .frameWidth = 1280, .frameHeight = 960});
        if (variant == 1) {
            person->box->x = 200.5f;
            person->box->y = 201.5f;
            person->box->width = 801.5f;
            person->box->height = 401.5f;
        }
        boxes.detections.push_back(std::move(person));
        if (variant == 2) {
            region.space->origin_x = region.space->origin_y = 0;
            region.space->extent_width = 640;
            region.space->extent_height = 480;
            region.explicitly_configured = false;
            observed->extent_width = 400;
        }
        if (variant == 3)
            observed->extent_width = 0;
        if (variant == 5)
            region.layer->infer_element_id = "other";
        if (variant == 6)
            observed->origin_x = -.5;
        if (variant == 8)
            boxes.detections.push_back(std::make_unique<BoxDetectionT>(*boxes.detections[0]));
        if (variant == 11)
            region.layer->producer->component = "wrong";
        open_perception_kit::FrameResults results;
        if (variant == 14 || variant == 15) {
            FrameContextT audio;
            audio.audio = std::make_unique<AudioFrameContextT>();
            audio.audio->object =
                open_perception_kit::makeObjectMeta(variant == 14 ? frame.video->object->id : 88);
            results.add(std::move(audio));
        }
        if (variant == 16) {
            auto collision = std::make_unique<BoxDetectionT>(*boxes.detections[0]);
            collision->object->id = frame.video->object->id;
            boxes.detections.push_back(std::move(collision));
        }
        if (variant != 10)
            results.add(frame);
        if (variant == 7)
            results.add(frame);
        if (variant == 4)
            results.add(region);
        if (variant == 12) {
            auto duplicate = region;
            duplicate.layer->infer_element_id = "other";
            results.add(std::move(duplicate));
        }
        if (variant != 9)
            results.add(region);
        if (variant == 13) {
            observed->extent_width = 400;
            presences.layer->infer_element_id.clear();
            ObjectTracksT tracks;
            auto track = std::make_unique<ObjectTrackT>();
            track->object = std::move(boxes.detections[0]->object);
            track->box = std::move(boxes.detections[0]->box);
            track->identity = testTrackIdentity(1);
            track->sample = testTrackingSample(1);
            tracks.tracks.push_back(std::move(track));
            results.add(std::move(tracks));
        } else {
            results.add(std::move(boxes));
        }
        results.add(std::move(presences));
        auto surface = makeSurface(RawImagePixelFormat::Bgra, 640, 480);
        opk::osd::DebugOverlayRequest request;
        request.surface = {.format = surface.format,
                           .width = surface.width,
                           .height = surface.height,
                           .planes = planeSpan(surface)};
        request.frameResults = &results;
        request.options.boxProducers.emplace();
        request.renderTimeMs = 799U;
        ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
        const bool valid =
            variant <= 2 || variant == 4 || variant == 5 || (variant >= 9 && variant != 15);
        EXPECT_EQ(activeAreaChanged(surface), valid);
        if (valid) {
            const int right = variant == 2 || variant == 13 ? 500 : 200;
            EXPECT_NE(planeRow(surface, 0, 100)[size_t{100} * 4], Sentinel);
            for (int y = 0; y < 480; ++y) {
                for (int x = 0; x < 640; ++x) {
                    if (x < 100 || x >= right || y < 100 || y >= 300) {
                        for (int channel = 0; channel < 4; ++channel) {
                            EXPECT_EQ(planeRow(surface, 0, y)[static_cast<size_t>(x) * 4 + channel],
                                      Sentinel);
                        }
                    }
                }
            }
        }
    }
}

TEST(DebugOverlayRendererTest, ImageLabelsStayVisibleWhilePersonBadgeBlinksInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makePersonAndImageClassificationFrameResults();

    for (const auto format : formats) {
        for (const auto timeMs : {1799U, 1800U}) {
            SCOPED_TRACE(::testing::Message() << static_cast<int>(format) << " at " << timeMs);
            auto surface = makeSurface(format, 320, 180);
            opk::osd::DebugOverlayRequest request;
            request.surface.format = format;
            request.surface.width = surface.width;
            request.surface.height = surface.height;
            request.surface.planes = planeSpan(surface);
            request.frameResults = &frameResults;
            request.renderTimeMs = timeMs;

            ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
            // The person badge is centered. The image labels occupy the bottom third.
            const auto &plane = surface.storage[0];
            const auto firstLabelRow = surface.height * 2 / 3;
            const auto *labelsBegin = planeRow(surface, 0, firstLabelRow);
            const auto changed = [](std::uint8_t byte) { return byte != Sentinel; };
            EXPECT_EQ(std::any_of(plane.bytes.data(), labelsBegin, changed), timeMs == 1799U);
            const auto labelChanged = [&](std::uint32_t offset) {
                for (auto y = firstLabelRow; y < surface.height; ++y) {
                    const auto *begin = planeRow(surface, 0, y) + offset;
                    if (std::any_of(begin, begin + plane.rowBytes / 4, changed)) {
                        return true;
                    }
                }
                return false;
            };
            EXPECT_TRUE(labelChanged(0)) << "left image label";
            EXPECT_TRUE(labelChanged(plane.rowBytes * 3 / 4)) << "right image label";
            expectPaddingUnchanged(surface);
        }
    }
}

TEST(DebugOverlayRendererTest, ClassificationsRequireUniqueValidDeclaredSubjects) {
    using namespace open_perception_kit::metadata;
    const auto cases = std::to_array<std::pair<std::string_view, bool>>({
        {"subjectless", true},
        {"missing", false},
        {"zero", false},
        {"valid-window", true},
        {"invalid-window", false},
        {"duplicate-window", false},
        {"cross-type-collision", false},
        {"valid-frame", true},
        {"invalid-frame", false},
        {"valid-box", true},
        {"invalid-box", false},
        {"valid-track", true},
        {"invalid-track", false},
        {"raw-audio", false},
        {"raw-audio-window-collision", false},
    });
    for (const auto &[mode, expected] : cases) {
        SCOPED_TRACE(mode);
        open_perception_kit::FrameResults results;
        ClassificationsT classifications;
        const auto producer =
            open_perception_kit::makeProducerInfo("classifier", "test", "Commands");
        classifications.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
        auto value = std::make_unique<ClassificationT>();
        value->kind = ClassificationKind::Categorical;
        value->label_set = "test:commands";
        if (mode != "subjectless")
            value->subject_id = mode == "zero" ? 0 : 42;
        auto candidate = std::make_unique<ClassificationCandidateT>();
        candidate->class_id = 0;
        candidate->confidence = 0.9f;
        candidate->text = "open";
        value->candidates.push_back(std::move(candidate));
        classifications.classifications.push_back(std::move(value));
        results.add(std::move(classifications));
        if (mode.find("window") != std::string_view::npos || mode == "cross-type-collision") {
            AudioWindowsT windows;
            auto window = std::make_unique<AudioWindowT>();
            window->object = open_perception_kit::makeObjectMeta(42);
            window->source_id = "test/pcm";
            window->session_id = "run";
            window->segment_index = 1;
            window->sample_rate_hz = mode == "invalid-window" ? 0 : 16000;
            window->window_end_sample = 512;
            if (mode == "duplicate-window") {
                auto invalid = std::make_unique<AudioWindowT>(*window);
                invalid->sample_rate_hz = 0;
                windows.windows.push_back(std::move(invalid));
            }
            windows.windows.push_back(std::move(window));
            results.add(std::move(windows));
        }
        if (mode.find("frame") != std::string_view::npos || mode == "cross-type-collision") {
            FrameContextT frame;
            frame.video = std::make_unique<VideoFrameContextT>();
            frame.video->object = open_perception_kit::makeObjectMeta(42);
            frame.video->original_width = mode == "invalid-frame" ? 0 : 320;
            frame.video->original_height = 180;
            results.add(std::move(frame));
        }
        if (mode.find("raw-audio") != std::string_view::npos) {
            FrameContextT frame;
            frame.audio = std::make_unique<AudioFrameContextT>();
            frame.audio->object = open_perception_kit::makeObjectMeta(42);
            frame.audio->original_frequency = 16000;
            frame.audio->original_channels = 1;
            frame.audio->original_sample_count = 512;
            results.add(std::move(frame));
        }
        if (mode.find("box") != std::string_view::npos ||
            mode.find("track") != std::string_view::npos) {
            BoxDetectionsT boxes;
            auto box = std::make_unique<BoxDetectionT>();
            box->object = open_perception_kit::makeObjectMeta(42);
            box->box =
                open_perception_kit::makeBoundingBox(10, 10, mode == "invalid-box" ? 0 : 20, 20);
            box->box->space = std::make_unique<ImageSpaceT>();
            box->box->space->frame_id = 1;
            box->box->space->width = 320;
            box->box->space->height = 180;
            box->box->space->extent_width = box->box->space->width;
            box->box->space->extent_height = box->box->space->height;
            if (mode.find("track") != std::string_view::npos) {
                ObjectTracksT tracks;
                auto track = std::make_unique<ObjectTrackT>();
                track->object = std::move(box->object);
                track->box = std::move(box->box);
                track->identity = testTrackIdentity(mode == "invalid-track" ? 0 : 7);
                track->sample = testTrackingSample(1);
                tracks.tracks.push_back(std::move(track));
                results.add(std::move(tracks));
            } else {
                boxes.detections.push_back(std::move(box));
                results.add(std::move(boxes));
            }
        }
        auto surface = makeSurface(RawImagePixelFormat::Bgra, 320, 180);
        opk::osd::DebugOverlayRequest request;
        request.surface = {surface.format, surface.width, surface.height, planeSpan(surface)};
        request.options.boxProducers = std::vector<std::string>{};
        request.frameResults = &results;
        ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
        EXPECT_EQ(activeAreaChanged(surface), expected);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, EmptyClassificationDoesNotPaintAHeading) {
    open_perception_kit::FrameResults results;
    open_perception_kit::metadata::ClassificationsT payload;
    const auto producer =
        open_perception_kit::makeProducerInfo("classifier", "test", "Empty classifier");
    payload.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
    auto value = std::make_unique<open_perception_kit::metadata::ClassificationT>();
    value->kind = open_perception_kit::metadata::ClassificationKind::Categorical;
    value->label_set = "test:labels";
    payload.classifications.push_back(std::move(value));
    results.add(std::move(payload));
    auto surface = makeSurface(RawImagePixelFormat::Bgra, 320, 180);
    opk::osd::DebugOverlayRequest request;
    request.surface.format = surface.format;
    request.surface.width = surface.width;
    request.surface.height = surface.height;
    request.surface.planes = planeSpan(surface);
    request.frameResults = &results;
    ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
    EXPECT_FALSE(activeAreaChanged(surface));
    expectPaddingUnchanged(surface);
}

TEST(DebugOverlayRendererTest, DrawsPerformanceOverlayInAllSupportedFormats) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };
    const auto frameResults = makePerformanceOverlayFrameResults();

    for (const auto format : formats) {
        auto surface = makeSurface(format, 180, 48);

        opk::osd::DebugOverlayRequest request;
        request.surface.format = format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frameResults;
        request.options.performanceOverlayEnabled = true;

        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn)
            << static_cast<int>(format);
        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(DebugOverlayRendererTest, DrawsPerformanceOverlayAsRectangularBlock) {
    const auto frameResults =
        makePerformanceOverlayFrameResults({{"A", 1.0}, {"STD/GENIMGPRE/YOLO-OBJDET", 1.18}}, 26.0);
    auto surface = makeSurface(RawImagePixelFormat::Bgra, 360, 80);

    opk::osd::DebugOverlayRequest request;
    request.surface.format = surface.format;
    request.surface.width = surface.width;
    request.surface.height = surface.height;
    request.surface.planes = planeSpan(surface);
    request.frameResults = &frameResults;
    request.options.performanceOverlayEnabled = true;

    ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);

    std::vector<int> changedRowWidths;
    for (std::uint32_t y = 0; y < surface.height; ++y) {
        const int rowWidth = changedBgraRowWidth(surface, y);
        if (rowWidth > 0) {
            changedRowWidths.push_back(rowWidth);
        }
    }

    ASSERT_FALSE(changedRowWidths.empty());
    const int blockWidth = changedRowWidths.front();
    EXPECT_GT(blockWidth, 200);
    for (const int rowWidth : changedRowWidths) {
        EXPECT_EQ(rowWidth, blockWidth);
    }
    expectPaddingUnchanged(surface);
}

TEST(DebugOverlayRendererTest, SkipsPerformanceOverlayWhenDisabled) {
    auto surface = makeSurface(RawImagePixelFormat::Bgra, 180, 48);
    const auto frameResults = makePerformanceOverlayFrameResults();

    opk::osd::DebugOverlayRequest request;
    request.surface.format = surface.format;
    request.surface.width = surface.width;
    request.surface.height = surface.height;
    request.surface.planes = planeSpan(surface);
    request.frameResults = &frameResults;
    request.options.performanceOverlayEnabled = false;

    EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
    EXPECT_FALSE(activeAreaChanged(surface));
    expectPaddingUnchanged(surface);
}

TEST(DebugOverlayRendererTest, ContactOutcomeDeterminesMarkerColourIndependentlyOfModelIndex) {
    for (const bool inContact : {false, true}) {
        for (const std::uint32_t selected : {0U, 1U}) {
            const auto frameResults = makeCameraContactFrameResults(inContact, selected);
            auto surface = makeSurface(RawImagePixelFormat::Bgra, 128, 96);
            opk::osd::DebugOverlayRequest request;
            request.surface.format = surface.format;
            request.surface.width = surface.width;
            request.surface.height = surface.height;
            request.surface.planes = planeSpan(surface);
            request.frameResults = &frameResults;
            ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
            const auto *const center = planeRow(surface, 0, 46) + std::size_t{64} * 4;
            EXPECT_EQ(center[0], 0);
            EXPECT_EQ(center[1], inContact ? 255 : 0);
            EXPECT_EQ(center[2], inContact ? 0 : 255);
        }
    }
}

TEST(DebugOverlayRendererTest, ContactUsesTheFullSubjectBoxBeforeRasterClipping) {
    struct Case {
        float x, y, width, height;
        int centerX, centerY, contactRadius, noContactRadius;
    };
    constexpr std::array<Case, 3> Cases{{
        {-10, 10, 20, 20, 0, 20, 18, 28},
        {118, 10, 20, 20, 128, 20, 18, 28},
        {-60, 0, 100, 80, -10, 40, 26, 46},
    }};
    for (const bool inContact : {false, true}) {
        for (const auto &value : Cases) {
            const auto base = makeCameraContactFrameResults(inContact);
            open_perception_kit::FrameResults results;
            base.for_each<open_perception_kit::metadata::BoxDetectionsT>([&](const auto &payload) {
                auto boxes = payload;
                auto &box = *boxes.detections[0]->box;
                box.x = value.x;
                box.y = value.y;
                box.width = value.width;
                box.height = value.height;
                results.add(std::move(boxes));
            });
            base.for_each<open_perception_kit::metadata::CameraContactsT>(
                [&](const auto &payload) { results.add(payload); });
            auto actual = makeSurface(RawImagePixelFormat::Bgra, 128, 96);
            auto expected = makeSurface(RawImagePixelFormat::Bgra, 128, 96);
            opk::osd::DebugOverlayRequest request;
            request.surface.format = actual.format;
            request.surface.width = actual.width;
            request.surface.height = actual.height;
            request.surface.planes = planeSpan(actual);
            request.frameResults = &results;
            request.options.boxProducers.emplace();
            ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
            SurfacePainter painter(
                expected.format, expected.width, expected.height, planeSpan(expected));
            const auto color = inContact ? opk::Colors::lime : opk::Colors::red;
            painter.drawCircle(value.centerX,
                               value.centerY,
                               inContact ? value.contactRadius : value.noContactRadius,
                               color,
                               inContact ? 5 : 8);
            painter.drawPoint(value.centerX, value.centerY, color, inContact ? 10 : 14);
            EXPECT_EQ(actual.storage[0].bytes, expected.storage[0].bytes);
        }
    }
}

TEST(DebugOverlayRendererTest, MaskMeaningAndCropOverridePresentationAndDerivationHints) {
    auto actual = makeSurface(RawImagePixelFormat::Bgra, 8, 8);
    auto expected = makeSurface(RawImagePixelFormat::Bgra, 8, 8);
    open_perception_kit::metadata::SegmentationMasksT payload;
    payload.layer =
        open_perception_kit::makeLayerInfo({.compositingMode = "backgroundReplacement"});
    auto mask = std::make_unique<open_perception_kit::metadata::SegmentationMaskT>();
    mask->object = open_perception_kit::makeObjectMeta(2, 999);
    mask->meaning = open_perception_kit::metadata::OpacityMeaning::RegionOpacity;
    opk::Bitmap bitmap(opk::Bitmap::Type::Uint8, 1, 1);
    bitmap.set8(0, 0, 128);
    mask->bitmap = open_perception_kit::makeBitmapData(bitmap,
                                                       {.width = 4,
                                                        .height = 4,
                                                        .frameId = 9,
                                                        .frameWidth = 8,
                                                        .frameHeight = 8,
                                                        .cropX = 2,
                                                        .cropY = 2});
    payload.masks.push_back(std::move(mask));
    open_perception_kit::FrameResults results;
    results.add(std::move(payload));
    opk::osd::DebugOverlayRequest request;
    request.surface.format = actual.format;
    request.surface.width = actual.width;
    request.surface.height = actual.height;
    request.surface.planes = planeSpan(actual);
    request.frameResults = &results;
    ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
    std::array<uint8_t, 64> expectedMask{};
    for (size_t y = 2; y < 6; ++y)
        for (size_t x = 2; x < 6; ++x)
            expectedMask[y * 8 + x] = 128;
    EXPECT_TRUE(opk::raster::blendSegmentationMask(
        {.format = expected.format, .width = 8, .height = 8, .planes = planeSpan(expected)},
        {.data = expectedMask.data(), .size = expectedMask.size(), .width = 8, .height = 8}));
    EXPECT_EQ(actual.storage[0].bytes, expected.storage[0].bytes);
}

TEST(DebugOverlayRendererTest, BoundedCropSamplingMatchesFullPlaneOracleAtFractionalEdges) {
    using namespace open_perception_kit::metadata;
    constexpr std::array formats{RawImagePixelFormat::Bgra,
                                 RawImagePixelFormat::Rgb,
                                 RawImagePixelFormat::I420,
                                 RawImagePixelFormat::Nv12,
                                 RawImagePixelFormat::Yuy2};
    constexpr std::array<std::array<double, 4>, 4> crops{
        {{0, 0, .5, .5}, {1, 1, 1, 1}, {2, 3, 9, 5}, {15, 15, 1, 1}}};
    const auto background = makeBackgroundImage();
    const std::array<uint8_t, 4> samples{255, 64, 128, 32};
    for (const auto format : formats) {
        for (const bool replace : {false, true}) {
            for (const auto &crop : crops) {
                SCOPED_TRACE(static_cast<int>(format));
                SCOPED_TRACE(replace);
                SCOPED_TRACE(crop[0]);
                auto actual = makeSurface(format, 8, 8);
                auto expected = makeSurface(format, 8, 8);
                SegmentationMasksT payload;
                auto mask = std::make_unique<SegmentationMaskT>();
                mask->meaning =
                    replace ? OpacityMeaning::BackgroundOpacity : OpacityMeaning::RegionOpacity;
                opk::Bitmap bitmap(opk::Bitmap::Type::Uint8, 2, 2);
                for (size_t i = 0; i < samples.size(); ++i)
                    bitmap.set8(i % 2, i / 2, samples[i]);
                mask->bitmap = open_perception_kit::makeBitmapData(
                    bitmap,
                    {.width = 16, .height = 16, .frameId = 7, .frameWidth = 16, .frameHeight = 16});
                auto &space = *mask->bitmap->space;
                space.origin_x = crop[0];
                space.origin_y = crop[1];
                space.extent_width = crop[2];
                space.extent_height = crop[3];
                payload.masks.push_back(std::move(mask));
                open_perception_kit::FrameResults results;
                results.add(std::move(payload));
                opk::osd::DebugOverlayRequest request;
                request.surface = {
                    .format = format, .width = 8, .height = 8, .planes = planeSpan(actual)};
                request.frameResults = &results;
                request.options.backgroundImage = &background;
                ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
                // Independent full-plane oracle: transform each target pixel center
                // into source coordinates before testing the half-open crop.
                std::array<uint8_t, 64> plane{};
                for (size_t y = 0; y < 8; ++y) {
                    for (size_t x = 0; x < 8; ++x) {
                        const double sx = 2 * x + 1, sy = 2 * y + 1;
                        if (sx < crop[0] || sx >= crop[0] + crop[2] || sy < crop[1] ||
                            sy >= crop[1] + crop[3])
                            continue;
                        const auto mx = static_cast<size_t>((sx - crop[0]) * 2 / crop[2]);
                        const auto my = static_cast<size_t>((sy - crop[1]) * 2 / crop[3]);
                        plane[y * 8 + x] = samples[my * 2 + mx];
                    }
                }
                const opk::raster::ImageSurfaceView surface{
                    .format = format, .width = 8, .height = 8, .planes = planeSpan(expected)};
                const opk::raster::MaskView view{
                    .data = plane.data(), .size = plane.size(), .width = 8, .height = 8};
                if (replace)
                    ASSERT_TRUE(opk::raster::replaceBackgroundFromMask(
                        surface, view, {.backgroundImage = &background}));
                else
                    ASSERT_TRUE(opk::raster::blendSegmentationMask(surface, view));
                for (size_t i = 0; i < actual.storage.size(); ++i)
                    EXPECT_EQ(actual.storage[i].bytes, expected.storage[i].bytes);
                expectPaddingUnchanged(actual);
            }
        }
    }
}

TEST(DebugOverlayRendererTest, InvalidPresenceScoresDoNotDrawANegativeOrPositiveBadge) {
    const auto frameResults =
        makePersonClassificationFrameResults(.8f, std::numeric_limits<float>::quiet_NaN());
    auto surface = makeSurface(RawImagePixelFormat::Bgra, 128, 96);
    opk::osd::DebugOverlayRequest request;
    request.surface.format = surface.format;
    request.surface.width = surface.width;
    request.surface.height = surface.height;
    request.surface.planes = planeSpan(surface);
    request.frameResults = &frameResults;
    request.renderTimeMs = 799U;
    ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
    EXPECT_FALSE(activeAreaChanged(surface));
}

TEST(DebugOverlayRendererTest, StructuredPerformancePreservesExistingPixels) {
    const auto frameResults = makePerformanceOverlayFrameResults();
    auto actual = makeSurface(RawImagePixelFormat::Bgra, 180, 48);
    auto expected = makeSurface(RawImagePixelFormat::Bgra, 180, 48);
    opk::osd::DebugOverlayRequest request;
    request.surface.format = actual.format;
    request.surface.width = actual.width;
    request.surface.height = actual.height;
    request.surface.planes = planeSpan(actual);
    request.frameResults = &frameResults;
    ASSERT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);

    // Golden display text from the former producer and rectangular alignment.
    SurfacePainter painter(expected.format, expected.width, expected.height, planeSpan(expected));
    const int lineHeight = static_cast<int>(SurfacePainter::measureText("M", 1).height);
    painter.drawText(10, 10, "OSD     :    1.23ms ", opk::Colors::lime, opk::Colors::black, 1);
    painter.drawText(
        10, 10 + lineHeight, "Pipeline:   60.0 FPS", opk::Colors::lime, opk::Colors::black, 1);
    EXPECT_EQ(actual.storage[0].bytes, expected.storage[0].bytes);
}

TEST(DebugOverlayRendererTest, StructuredTrackLabelPreservesExistingPixelsAndSkipsAmbiguousTrails) {
    open_perception_kit::metadata::ObjectTracksT tracks;
    tracks.layer = open_perception_kit::makeLayerInfo({});
    auto track = std::make_unique<open_perception_kit::metadata::ObjectTrackT>();
    track->identity = testTrackIdentity(1);
    track->sample = testTrackingSample(1);
    track->association = std::make_unique<open_perception_kit::metadata::TrackAssociationT>();
    track->association->kind = open_perception_kit::metadata::TrackAssociationKind::New;
    track->text = "person";
    track->box = open_perception_kit::makeImageBoundingBox(
        {.width = 240, .height = 80, .frameId = 1, .frameWidth = 240, .frameHeight = 80},
        10,
        10,
        40,
        40);
    open_perception_kit::metadata::BoxDetectionsT oldDisplay;
    oldDisplay.layer = std::make_unique<open_perception_kit::metadata::LayerInfoT>(*tracks.layer);
    auto box = std::make_unique<open_perception_kit::metadata::BoxDetectionT>();
    box->box = std::make_unique<open_perception_kit::metadata::BoundingBoxT>(*track->box);
    box->text = "person [ID:1 NEW]";
    oldDisplay.detections.push_back(std::move(box));
    tracks.tracks.push_back(std::move(track));
    open_perception_kit::FrameResults actualFrame, expectedFrame;
    actualFrame.add(std::move(tracks));
    expectedFrame.add(std::move(oldDisplay));
    auto actual = makeSurface(RawImagePixelFormat::Bgra, 240, 80);
    auto expected = makeSurface(RawImagePixelFormat::Bgra, 240, 80);
    const auto render = [](SurfaceStorage &surface,
                           const open_perception_kit::FrameResults &frame) {
        opk::osd::DebugOverlayRequest request;
        request.surface.format = surface.format;
        request.surface.width = surface.width;
        request.surface.height = surface.height;
        request.surface.planes = planeSpan(surface);
        request.frameResults = &frame;
        EXPECT_EQ(opk::osd::drawDebugOverlay(request), opk::osd::DebugOverlayStatus::Drawn);
    };
    render(actual, actualFrame);
    render(expected, expectedFrame);
    EXPECT_EQ(actual.storage[0].bytes, expected.storage[0].bytes);
    auto duplicate = makeTrackTraceFrameResults();
    const auto original = makeTrackTraceFrameResults();
    original.for_each<open_perception_kit::metadata::TrackTracesT>(
        [&](const auto &payload) { duplicate.add(payload); });
    auto untouched = makeSurface(RawImagePixelFormat::Bgra, 240, 80);
    render(untouched, duplicate);
    EXPECT_FALSE(activeAreaChanged(untouched));
}

TEST(DebugOverlayRendererTest, PerformancePreservesMissingAndZeroMeasurements) {
    open_perception_kit::metadata::PerformanceMeasurementsT payload;
    payload.pixel_format = "BGRA";
    payload.frame_rate = std::make_unique<open_perception_kit::metadata::FrameRateT>();
    auto timing = std::make_unique<open_perception_kit::metadata::ScopeTimingT>();
    timing->name = "Stage: retry";
    timing->mean_ms = 0.0;
    timing->p95_ms = 1.125;
    payload.timings.push_back(std::move(timing));
    open_perception_kit::FrameResults original;
    original.add(std::move(payload));
    const open_perception_kit::FrameResults decoded(open_perception_kit::serialize(original));
    const auto ref = decoded.get<open_perception_kit::metadata::PerformanceMeasurementsT>();
    if (!ref) {
        ADD_FAILURE() << "missing PerformanceMeasurements payload";
        return;
    }
    const auto &measurements = ref->value();
    ASSERT_TRUE(measurements.frame_rate);
    EXPECT_FALSE(measurements.frame_rate->fps);
    ASSERT_EQ(measurements.timings.size(), 1U);
    ASSERT_TRUE(measurements.timings[0]->mean_ms);
    EXPECT_DOUBLE_EQ(measurements.timings[0]->mean_ms.value_or(-1.0), 0.0);
    const std::vector<std::pair<std::string, std::string>> expected{
        {"Pixel format", "BGRA"},
        {"Stage: retry", "   0.00ms (p95: 1.12ms)"},
        {"Pipeline", "   --.- FPS"}};
    EXPECT_EQ(open_perception_kit::formatPerformanceRows(measurements), expected);
}

TEST(SurfacePainterTest, DrawsAndClipsAllSupportedFormatsWithoutTouchingPadding) {
    constexpr std::array formats{
        RawImagePixelFormat::Bgra,
        RawImagePixelFormat::Rgb,
        RawImagePixelFormat::I420,
        RawImagePixelFormat::Nv12,
        RawImagePixelFormat::Yuy2,
    };

    for (const auto format : formats) {
        auto surface = makeSurface(format, 9, 7);
        SurfacePainter painter(format, surface.width, surface.height, planeSpan(surface));
        ASSERT_TRUE(painter.valid()) << static_cast<int>(format);

        painter.drawRect(-1000, -1000, 1004, 1004, opk::Colors::red, 2);
        painter.drawLine(-1000, 3, 1000000, 3, opk::Colors::lime, 2);
        painter.drawCircle(4, 3, 5, opk::Colors::blue, 3);

        EXPECT_TRUE(activeAreaChanged(surface)) << static_cast<int>(format);
        expectPaddingUnchanged(surface);
    }
}

TEST(SurfacePainterTest, TextUsesBackgroundAnchorAndScale) {
    auto surface = makeSurface(RawImagePixelFormat::Bgra, 40, 30);
    SurfacePainter painter(
        RawImagePixelFormat::Bgra, surface.width, surface.height, planeSpan(surface));
    ASSERT_TRUE(painter.valid());

    const auto metrics = SurfacePainter::measureText("A+1", 2);
    EXPECT_EQ(metrics.width, 52);
    EXPECT_EQ(metrics.height, 24);

    painter.drawText(
        39, 29, "A+1", opk::Colors::white, opk::Colors::black, 2, TextAnchor::BottomRight);
    EXPECT_TRUE(activeAreaChanged(surface));
    expectPaddingUnchanged(surface);

    const auto before = surface.storage[0].bytes;
    painter.drawText(0, 0, "", opk::Colors::white, opk::Colors::black);
    EXPECT_EQ(surface.storage[0].bytes, before);
}

TEST(SurfacePainterTest, ThicknessLessThanOneIsNormalized) {
    auto surface = makeSurface(RawImagePixelFormat::Rgb, 10, 10);
    SurfacePainter painter(
        RawImagePixelFormat::Rgb, surface.width, surface.height, planeSpan(surface));
    ASSERT_TRUE(painter.valid());

    painter.drawRect(2, 2, 5, 5, opk::Colors::red, 0);
    painter.drawLine(0, 0, 9, 9, opk::Colors::lime, -5);
    painter.drawCircle(5, 5, 3, opk::Colors::blue, 20);

    EXPECT_TRUE(activeAreaChanged(surface));
    expectPaddingUnchanged(surface);
}

TEST(SurfacePainterTest, CanUseMappedPixelBufferVideoFramePlanes) {
    constexpr std::uint32_t width = 8;
    constexpr std::uint32_t height = 6;
    constexpr std::uint32_t stride = width * 4;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(stride) * height, Sentinel);
    auto frame = opk::mediaio::makePixelBufferVideoFrame(pixels.data(),
                                                         pixels.size(),
                                                         width,
                                                         height,
                                                         RawImagePixelFormat::Bgra,
                                                         stride,
                                                         opk::AccessMode::ReadWrite);
    ASSERT_NE(frame, nullptr);
    auto mapped = frame->map(opk::AccessMode::ReadWrite);
    ASSERT_NE(mapped, nullptr);

    std::array<ImagePlaneDesc, opk::MaxImagePlaneCount> planes{};
    std::size_t planeCount = 0;
    for (const auto &plane : mapped->planes()) {
        planes[planeCount++] = {
            nullptr,
            static_cast<std::uint8_t *>(plane.mutableData()),
            plane.byteSize(),
            plane.strideBytes(),
        };
    }

    SurfacePainter painter(mapped->format(),
                           mapped->width(),
                           mapped->height(),
                           std::span<ImagePlaneDesc>(planes.data(), planeCount),
                           mapped->yuvColorMatrix(),
                           mapped->yuvRange());
    ASSERT_TRUE(painter.valid());
    painter.drawText(0, 0, "OK", opk::Colors::white, opk::Colors::black);

    EXPECT_NE(std::find_if(pixels.begin(),
                           pixels.end(),
                           [](std::uint8_t value) { return value != Sentinel; }),
              pixels.end());
}
