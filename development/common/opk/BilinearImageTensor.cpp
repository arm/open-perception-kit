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

#include "opk/BilinearImageTensor.h"
#include "opk/ImageResize.h"
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace opk {
namespace {
constexpr size_t RgbChannels = 3;
constexpr size_t BgraChannels = 4;
constexpr float ByteMaximum = std::numeric_limits<uint8_t>::max();

// Keep the arithmetic kernels out of line: GCC loses loop vectorization when inlined here.
template <size_t SourceChannels, bool Hwc>
[[gnu::noinline]] void packRows(float *const output,
                                const uint8_t *const source,
                                const size_t width,
                                const size_t height,
                                const size_t canvasWidth,
                                const size_t left,
                                const size_t top,
                                const size_t sourceChannel,
                                const float mean,
                                const float deviation) {
    constexpr size_t DestinationStride = Hwc ? RgbChannels : 1;
    for (size_t y = 0; y < height; ++y) {
        float *const row = output + ((y + top) * canvasWidth + left) * DestinationStride;
        const uint8_t *const samples = source + y * width * SourceChannels + sourceChannel;
        for (size_t x = 0; x < width; ++x) {
            const float unit = samples[x * SourceChannels] / ByteMaximum;
            row[x * DestinationStride] = (unit - mean) / deviation;
        }
    }
}

template <size_t Stride>
[[gnu::noinline]] void fillRange(float *const output, const size_t count, const float value) {
    for (size_t x = 0; x < count; ++x) {
        output[x * Stride] = value;
    }
}

template <bool Hwc>
void fillBorders(float *const output,
                 const size_t canvasWidth,
                 const size_t canvasHeight,
                 const size_t left,
                 const size_t top,
                 const size_t width,
                 const size_t height,
                 const float value) {
    constexpr size_t Stride = Hwc ? RgbChannels : 1;
    fillRange<Stride>(output, top * canvasWidth, value);
    // Avoid forming a pointer beyond the allocation for an empty interleaved border.
    if (top + height < canvasHeight) {
        fillRange<Stride>(output + (top + height) * canvasWidth * Stride,
                          (canvasHeight - top - height) * canvasWidth,
                          value);
    }
    for (size_t y = top; y < top + height; ++y) {
        float *const row = output + y * canvasWidth * Stride;
        fillRange<Stride>(row, left, value);
        if (left + width < canvasWidth) {
            fillRange<Stride>(row + (left + width) * Stride, canvasWidth - left - width, value);
        }
    }
}
// Python round() uses ties-to-even; preserve the qualified fixed-canvas geometry.
size_t roundEven(const double value) {
    const double lower = std::floor(value);
    const auto integer = static_cast<size_t>(lower);
    return integer + (value - lower > 0.5 || (value - lower == 0.5 && integer % 2 != 0));
}
} // namespace

PixelRect bilinearLetterboxRect(const size_t width,
                                const size_t height,
                                const size_t canvasWidth,
                                const size_t canvasHeight) {
    const double scale = std::min(static_cast<double>(canvasWidth) / width,
                                  static_cast<double>(canvasHeight) / height);
    // A nonempty thin crop still occupies one pixel on its short axis.
    PixelRect result{};
    result.width = std::clamp(roundEven(width * scale), size_t{1}, canvasWidth);
    result.height = std::clamp(roundEven(height * scale), size_t{1}, canvasHeight);
    result.x = (canvasWidth - result.width) / 2;
    result.y = (canvasHeight - result.height) / 2;
    return result;
}

bool supportsBilinearImageTensor(const ModelInput &input) {
    const bool hwc = input.dataKind == DataKind::ImageRgbHwc;
    const bool color =
        hwc || input.dataKind == DataKind::ImageBgrChw || input.dataKind == DataKind::ImageRgbChw;
    size_t width = 0, height = 0;
    return color && input.valueType == Dtype::Float32 && input.shape.rank == 4 &&
           input.shape.dims[0] == 1 && input.tryGetImageTensorSize(width, height) &&
           width <= std::numeric_limits<size_t>::max() / RgbChannels / sizeof(float) / height &&
           input.valueInputs.empty() && input.matchShapeOutputIndex == InvalidTensorIndex;
}

namespace {
struct SourceImage {
    std::span<const uint8_t> pixels;
    size_t width;
    size_t height;
    size_t stride;
    RawImagePixelFormat format;

    size_t channels() const {
        return format == RawImagePixelFormat::Bgra ? BgraChannels : RgbChannels;
    }
};

Result<PixelRect> validatedCanvas(const SourceImage &source, const ModelInput &input) {
    const auto &[pixels, width, height, stride, format] = source;
    size_t canvasWidth = 0, canvasHeight = 0;
    const size_t channels = source.channels();
    const size_t limit = std::numeric_limits<size_t>::max();
    const bool supportedSourceFormat =
        format == RawImagePixelFormat::Bgra || format == RawImagePixelFormat::Rgb;
    const bool validSourceDimensions =
        width > 0 && height > 0 && width <= limit / channels && stride >= width * channels;
    // The dimension checks guarantee a nonzero stride and a representable row size.
    const bool validSourceStorage = validSourceDimensions &&
                                    height - 1 <= (limit - width * channels) / stride &&
                                    pixels.size() >= (height - 1) * stride + width * channels;

    if (!supportedSourceFormat || !validSourceStorage || !supportsBilinearImageTensor(input) ||
        !input.tryGetImageTensorSize(canvasWidth, canvasHeight)) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData,
                                        "Bilinear preprocessing requires valid RGB/BGRA bytes and "
                                        "a fixed Float32 RGB/BGR canvas"));
    }
    const std::array means{input.mean.r, input.mean.g, input.mean.b};
    const std::array deviations{input.std.r, input.std.g, input.std.b};
    const std::array padding{input.letterboxRed, input.letterboxGreen, input.letterboxBlue};
    for (size_t c = 0; c < RgbChannels; ++c) {
        if (!std::isfinite(means[c]) || !std::isfinite(deviations[c]) || deviations[c] <= 0 ||
            !std::isfinite(padding[c]) || padding[c] < 0 || padding[c] > 1) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidData, "Invalid bilinear normalization/padding"));
        }
    }
    return PixelRect{0, 0, canvasWidth, canvasHeight};
}

void stretchImage(const SourceImage &source,
                  const ModelInput &input,
                  const PixelRect &canvas,
                  const std::span<float> output) {
    const auto &[pixels, width, height, stride, format] = source;
    const auto canvasWidth = canvas.width;
    const auto canvasHeight = canvas.height;
    const auto channels = source.channels();
    const bool bgra = format == RawImagePixelFormat::Bgra;
    const bool hwc = input.dataKind == DataKind::ImageRgbHwc;
    const bool bgr = input.dataKind == DataKind::ImageBgrChw;
    const std::array means{input.mean.r, input.mean.g, input.mean.b};
    const std::array deviations{input.std.r, input.std.g, input.std.b};
    const size_t plane = canvasWidth * canvasHeight;
    std::vector<LinearImageSample> horizontal(canvasWidth);
    for (size_t x = 0; x < canvasWidth; ++x) {
        horizontal[x] = linearImageSample(x, width, canvasWidth);
    }
    for (size_t y = 0; y < canvasHeight; ++y) {
        const auto sy = linearImageSample(y, height, canvasHeight);
        for (size_t x = 0; x < canvasWidth; ++x) {
            const auto &sx = horizontal[x];
            const size_t position = y * canvasWidth + x;
            for (size_t c = 0; c < RgbChannels; ++c) {
                const size_t rgbChannel = bgr ? RgbChannels - 1 - c : c;
                const size_t channel = bgra ? RgbChannels - 1 - rgbChannel : rgbChannel;
                const auto sample = [&](const size_t row, const size_t column) {
                    return pixels[row * stride + column * channels + channel] / ByteMaximum;
                };
                const float top = (1.0F - sx.weight) * sample(sy.first, sx.first) +
                                  sx.weight * sample(sy.first, sx.second);
                const float bottom = (1.0F - sx.weight) * sample(sy.second, sx.first) +
                                     sx.weight * sample(sy.second, sx.second);
                const float value = (1.0F - sy.weight) * top + sy.weight * bottom;
                const size_t index = hwc ? position * RgbChannels + c : c * plane + position;
                output[index] = (value - means[c]) / deviations[c];
            }
        }
    }
}

template <size_t SourceChannels, bool Hwc>
void packLetterbox(const std::span<const uint8_t> resized,
                   const ModelInput &input,
                   const PixelRect &canvas,
                   const PixelRect &inner,
                   const std::span<float> output) {
    const bool bgr = input.dataKind == DataKind::ImageBgrChw;
    const std::array means{input.mean.r, input.mean.g, input.mean.b};
    const std::array deviations{input.std.r, input.std.g, input.std.b};
    const std::array padding{input.letterboxRed, input.letterboxGreen, input.letterboxBlue};
    const size_t plane = canvas.width * canvas.height;
    for (size_t c = 0; c < RgbChannels; ++c) {
        const size_t rgbChannel = bgr ? RgbChannels - 1 - c : c;
        const float pad = (padding[rgbChannel] - means[c]) / deviations[c];
        float *const destination = output.data() + (Hwc ? c : c * plane);
        fillBorders<Hwc>(destination,
                         canvas.width,
                         canvas.height,
                         inner.x,
                         inner.y,
                         inner.width,
                         inner.height,
                         pad);
        const size_t sourceChannel =
            SourceChannels == BgraChannels ? RgbChannels - 1 - rgbChannel : rgbChannel;
        packRows<SourceChannels, Hwc>(destination,
                                      resized.data(),
                                      inner.width,
                                      inner.height,
                                      canvas.width,
                                      inner.x,
                                      inner.y,
                                      sourceChannel,
                                      means[c],
                                      deviations[c]);
    }
}

Result<PixelRect> renderImage(const SourceImage &source,
                              const ModelInput &input,
                              const PixelRect &canvas,
                              const std::span<float> output) {
    const auto &[pixels, width, height, stride, format] = source;
    const auto canvasWidth = canvas.width;
    const auto canvasHeight = canvas.height;
    const size_t plane = canvasWidth * canvasHeight;
    if (output.size() != RgbChannels * plane) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData, "Bilinear output differs from tensor capacity"));
    }
    if (!input.keepAspectRatio) {
        stretchImage(source, input, canvas, output);
        return canvas;
    }

    const auto channels = source.channels();
    const bool bgra = format == RawImagePixelFormat::Bgra;
    const PixelRect result = bilinearLetterboxRect(width, height, canvasWidth, canvasHeight);
    const auto resized =
        resizeBilinear(pixels, width, height, stride, channels, result.width, result.height);
    if (!resized) {
        return tl::unexpected(resized.error());
    }
    if (bgra) {
        if (input.dataKind == DataKind::ImageRgbHwc) {
            packLetterbox<BgraChannels, true>(*resized, input, canvas, result, output);
        } else {
            packLetterbox<BgraChannels, false>(*resized, input, canvas, result, output);
        }
    } else if (input.dataKind == DataKind::ImageRgbHwc) {
        packLetterbox<RgbChannels, true>(*resized, input, canvas, result, output);
    } else {
        packLetterbox<RgbChannels, false>(*resized, input, canvas, result, output);
    }
    return result;
}
} // namespace

Result<PixelRect> writeBilinearImageTensor(const std::span<const uint8_t> pixels,
                                           const size_t width,
                                           const size_t height,
                                           const size_t stride,
                                           const RawImagePixelFormat format,
                                           const ModelInput &input,
                                           const std::span<float> output) {
    const SourceImage source{pixels, width, height, stride, format};
    const auto canvas = validatedCanvas(source, input);
    if (!canvas) {
        return tl::unexpected(canvas.error());
    }
    try {
        return renderImage(source, input, *canvas, output);
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, error.what()));
    }
}

Result<BilinearImageTensor> buildBilinearImageTensor(const std::span<const uint8_t> pixels,
                                                     const size_t width,
                                                     const size_t height,
                                                     const size_t stride,
                                                     const RawImagePixelFormat format,
                                                     const ModelInput &input) {
    const SourceImage source{pixels, width, height, stride, format};
    const auto canvas = validatedCanvas(source, input);
    if (!canvas) {
        return tl::unexpected(canvas.error());
    }
    try {
        std::vector<float> output(canvas->width * canvas->height * RgbChannels);
        const auto rect = renderImage(source, input, *canvas, output);
        if (!rect) {
            return tl::unexpected(rect.error());
        }
        return BilinearImageTensor{std::move(output), rect->x, rect->y, rect->width, rect->height};
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, error.what()));
    }
}
} // namespace opk
