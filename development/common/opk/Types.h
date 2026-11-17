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

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

#include "opk/Color.h"

namespace opk {

#if defined(__arm__) || defined(__aarch64__)
using f16_type = __fp16;
#elif defined(__x86_64__)
using f16_type = _Float16;
#else
#error Unsupported architecture
#endif

/// @brief Alias for uint8_t tensor element type.
using Uint8 = uint8_t;
/// @brief Alias for signed char tensor element type.
using Int8 = signed char;
/// @brief Alias for 16-bit float tensor element type.
using Float16 = f16_type;
/// @brief Alias for 32-bit float tensor element type.
using Float32 = float;
/// @brief Alias for 64-bit signed integer tensor element type.
using Int64 = int64_t;

/**
 * @brief Tensor element data type.
 */
enum class Dtype { Uint8, Int8, Float16, Float32, Int64 };

/// @brief Type-erased pointer to tensor data.
using ValuePointer = void *;

/**
 * @brief Returns the byte size of a single element of the given data type.
 * @param type Tensor element data type.
 * @return Byte size of one element.
 */
inline size_t getValueTypeByteSize(Dtype type) {
    switch (type) {
    case Dtype::Int8:
    case Dtype::Uint8:
        return 1;
    case Dtype::Float16:
        return 2;
    case Dtype::Float32:
        return 4;
    case Dtype::Int64:
        return 8;
    }
    throw std::invalid_argument("Unknown Dtype in getValueTypeByteSize()");
}

/**
 * @brief Audio sample storage type.
 */
enum class AudioSampleType { U8, S16, S24, S32, F32 };

/**
 * @brief Returns the byte size of one audio sample of the given type.
 * @param t Audio sample storage type.
 * @return Byte size of one sample.
 */
inline size_t getAudioSampleByteSize(AudioSampleType t) {
    switch (t) {
    case AudioSampleType::U8:
        return 1;
    case AudioSampleType::S16:
        return 2;
    case AudioSampleType::S24:
        return 3;
    case AudioSampleType::S32:
    case AudioSampleType::F32:
        return 4;
    }
    throw std::invalid_argument("Unknown AudioSampleType in getAudioSampleByteSize()");
}

/**
 * @brief Per-channel quantization scale and zero-point.
 */
struct QuantizationArgs {
    float scale = 1.0f;     ///< Quantization scale factor.
    float zeroPoint = 0.0f; ///< Quantization zero point.
};

/**
 * @brief Per-channel normalisation mean and standard deviation helpers.
 */
struct MeanStd {
    /**
     * @brief Returns true if @p value equals the default mean (0, 0, 0).
     * @param value Per-channel mean colour to test.
     */
    static bool isDefaultMean(const opk::Colorf &value) {
        if (value.r != 0.0f || value.g != 0.0f || value.b != 0.0f)
            return false;
        return true;
    }

    /**
     * @brief Returns true if @p value equals the default std (1, 1, 1).
     * @param value Per-channel standard deviation colour to test.
     */
    static bool isDefaultStd(const opk::Colorf &value) {
        if (value.r != 1.0f || value.g != 1.0f || value.b != 1.0f)
            return false;
        return true;
    }
};

/**
 * @brief Raw image/video buffer pixel layout before tensor preprocessing.
 */
enum class RawImagePixelFormat {
    Unknown, ///< Unspecified or unsupported raw image format.
    Bgra,    ///< Interleaved 8-bit BGRA pixels.
    Rgb,     ///< Interleaved 8-bit RGB pixels.
    Gray,    ///< Single-plane 8-bit grayscale pixels.
    I420,    ///< Planar 8-bit YUV 4:2:0 with separate Y, U, and V planes.
    Nv12,    ///< Semi-planar 8-bit YUV 4:2:0 with Y plane and interleaved UV plane.
    Yuy2,    ///< Packed 8-bit YUY2/YUV 4:2:2 pixels in Y0 U0 Y1 V0 byte order.
};

/**
 * @brief Indicates whether a tensor is used as model input or output.
 */
enum class TensorInOut { In, Out };

/**
 * @brief Describes the semantic content stored in a tensor.
 */
enum class DataKind {
    Unknown = 0,
    ImageRgbChw,  ///< Planar RGB image, layout RRRGGGBBB.
    ImageRgbHwc,  ///< Interleaved RGB image, layout RGBRGBRGB.
    ImageBgraHwc, ///< Interleaved BGRA image, layout BGRABGRA.
    ImageGray,    ///< Single-channel greyscale image.

    AudioPcm,    ///< PCM audio samples.
    AudioLogMel, ///< Log-mel audio samples.

    RawTensorData, ///< Raw (possibly quantized) tensor data, e.g. a model output buffer.

    Value,   ///< Single scalar value.
    Vector2, ///< Two scalar values.
    Vector3, ///< Three scalar values.
    Vector4, ///< Four scalar values.

    ImageBgrChw ///< Planar BGR image, layout BBBGGGRRR.
};

/**
 * @brief YUV-to-RGB conversion matrix family.
 */
enum class YuvColorMatrix {
    Unknown, ///< Unspecified or unsupported matrix.
    Bt601,   ///< ITU-R BT.601 matrix, commonly used for SD video.
    Bt709,   ///< ITU-R BT.709 matrix, commonly used for HD video.
    Bt2020,  ///< ITU-R BT.2020 matrix, commonly used for UHD video.
};

/**
 * @brief Encoded numeric range used by YUV samples.
 */
enum class YuvRange {
    Unknown, ///< Unspecified or unsupported range.
    Full,    ///< Full-range samples, usually Y/U/V 0..255 for 8-bit formats.
    Limited, ///< Video-range samples, usually Y 16..235 and U/V 16..240 for 8-bit formats.
};

/**
 * @brief Luma coefficients used to derive YUV-to-RGB conversion constants.
 */
struct YuvToRgbCoefficients {
    float kr = 0.0f; ///< Red luma coefficient.
    float kb = 0.0f; ///< Blue luma coefficient.
};

/**
 * @brief Returns the luma coefficients for a supported YUV color matrix.
 * @param matrix Matrix family.
 * @return Red and blue luma coefficients for the requested matrix.
 * @throws std::invalid_argument if @p matrix is unknown or unsupported.
 */
inline YuvToRgbCoefficients getYuvToRgbCoefficients(YuvColorMatrix matrix) {
    using enum YuvColorMatrix;

    switch (matrix) {
    case Bt601:
        return {0.299f, 0.114f};
    case Bt709:
        return {0.2126f, 0.0722f};
    case Bt2020:
        return {0.2627f, 0.0593f};
    default:
        throw std::invalid_argument("Unknown YUV color matrix in getYuvToRgbCoefficients()");
    }
}

/**
 * @brief Returns true if @p kind represents a scalar or small vector data kind.
 * @param kind DataKind to test.
 */
inline bool isScalarDataKind(DataKind kind) {
    switch (kind) {
    case DataKind::Value:
    case DataKind::Vector2:
    case DataKind::Vector3:
    case DataKind::Vector4:
        return true;
    default:
        return false;
    }
}

/// @brief Maximum number of input or output tensors per inference op.
constexpr size_t MaxTensorCount = 16;
/// @brief Sentinel value for an uninitialised or invalid tensor index.
constexpr size_t InvalidTensorIndex = std::numeric_limits<size_t>::max();

/**
 * @brief Physical and model image dimensions associated with an inference.
 */
struct ImageInferenceMetadata {
    size_t width = 0;           ///< Physical image width in pixels.
    size_t height = 0;          ///< Physical image height in pixels.
    size_t modelWidth = 0;      ///< Input tensor width expected by the model.
    size_t modelHeight = 0;     ///< Input tensor height expected by the model.
    size_t letterboxLeft = 0;   ///< Left padding in model input pixels.
    size_t letterboxRight = 0;  ///< Right padding in model input pixels.
    size_t letterboxTop = 0;    ///< Top padding in model input pixels.
    size_t letterboxBottom = 0; ///< Bottom padding in model input pixels.
    uint64_t frameId = 0;       ///< Identity of the source image coordinate basis.
    uint32_t frameWidth = 0;    ///< Full source frame width, before cropping.
    uint32_t frameHeight = 0;   ///< Full source frame height, before cropping.
    size_t cropX = 0;           ///< Crop origin in full source frame pixels.
    size_t cropY = 0;           ///< Crop origin in full source frame pixels.
};

/// Timing of the selected mono 16 kHz audio window. Timestamps are media PTS,
/// compensated for resampling delay, not wall-clock or processing timestamps.
struct AudioInferenceMetadata {
    /// First window after a stream reset; reset recurrent and audio parser state.
    bool discontinuity = false;
    size_t hopSampleCount = 0;
    uint64_t windowStartSample = 0;
    uint64_t windowEndSample = 0;
    std::optional<uint64_t> windowStartTimestampNs;
    std::optional<uint64_t> windowEndTimestampNs;
    /// RMS of the scheduled PCM before model normalization; absent until preprocessing succeeds.
    std::optional<double> pcmRms;
    std::string sourceId;      ///< Logical normalized PCM source, independent of input buffers.
    std::string sessionId;     ///< Opaque source-binding identity.
    uint64_t segmentIndex = 0; ///< One-based continuity segment, advanced on reset/execution.
    uint32_t sampleRateHz = 0; ///< Processing rate; zero means no declared audio context.
};

/**
 * @brief Contextual information about a single inference execution.
 */
struct InferenceInfo {
    uint64_t parentId = 0;        ///< Object ID of the parent FrameResults item.
    std::string modelName;        ///< Model descriptor name.
    std::string inferElementId;   ///< GStreamer element id of the originating opkinfer.
    ImageInferenceMetadata image; ///< Image geometry for this inference.
    AudioInferenceMetadata audio; ///< Audio window positions and presentation timing.
};

/**
 * @brief Axis-aligned pixel rectangle.
 */
struct PixelRect {
    size_t x = 0;      ///< Left edge in pixels.
    size_t y = 0;      ///< Top edge in pixels.
    size_t width = 0;  ///< Width in pixels.
    size_t height = 0; ///< Height in pixels.

    /**
     * @brief Returns true if the rectangle has zero area.
     */
    bool isEmpty() const {
        return width == 0 || height == 0;
    }

    /**
     * @brief Returns true if the rectangle fits entirely within the given surface dimensions.
     * @param surfaceWidth Surface width in pixels.
     * @param surfaceHeight Surface height in pixels.
     */
    bool fitsWithin(size_t surfaceWidth, size_t surfaceHeight) const {
        return x <= surfaceWidth && y <= surfaceHeight && width <= surfaceWidth - x &&
               height <= surfaceHeight - y;
    }
};

/**
 * @brief Pixel sampling mode for image resizing operations.
 */
enum class Sampling {
    Nearest, ///< Nearest-neighbour sampling.
    Linear   ///< Bilinear sampling (reserved, not yet supported).
};

/**
 * @brief Describes a tensor feedback loop, copying an output tensor back as a future input.
 */
struct TensorFeedback {
    /**
     * @brief Copy mode for the feedback operation.
     */
    enum class Mode {
        Copy ///< Direct buffer copy.
    };

    size_t fromOutputTensorIndex = 0; ///< Source output tensor index.
    size_t toInputTensorIndex = 0;    ///< Destination input tensor index.
    Mode mode = Mode::Copy;           ///< Feedback copy mode.
};

/**
 * @brief Describes where externally supplied media or tensor memory is stored.
 */
enum class MemoryType {
    Unknown = 0, ///< Memory backend is unspecified or unsupported.
    Host,        ///< CPU-addressable host memory.
    DmaBuf,      ///< Linux DMA-BUF file-descriptor backed memory.
};

/**
 * @brief Describes permitted access for a non-owning memory view.
 */
enum class AccessMode {
    Unknown = 0, ///< Access permissions are unspecified.
    Read,        ///< Memory may be read but not written.
    Write,       ///< Memory may be written but not read.
    ReadWrite,   ///< Memory may be read and written.
};

} // namespace opk
