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
#include "preproc/GenericImageTensorBuilder.h"
#include "preproc/CpuImageKernels.h"
#include "preproc/CpuImageKernelsI420.h"
#include "preproc/CpuImageKernelsNv12.h"
#include "preproc/CpuImageKernelsYuy2.h"

#include "Log.h"
#include <fmt/core.h>
#include <magic_enum/magic_enum.hpp>

#include <algorithm>
#include <string>

using namespace opk::stdop::preproc;

namespace {

using ImageKernel = bool (*)(const opk::ImageOpDesc &, const opk::ImageOpDesc &, opk::Sampling);

struct KernelMapping {
    opk::RawImagePixelFormat sourceFormat;
    opk::Dtype sourceType;
    opk::DataKind destinationKind;
    opk::Dtype destinationType;
    ImageKernel kernel;
};

constexpr KernelMapping kKernelMappings[] = {
    {opk::RawImagePixelFormat::Bgra,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOps::StretchBlit_Bgra8_Hwc_Full_Rgbf32_Full_Chw},
    {opk::RawImagePixelFormat::Bgra,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOps::StretchBlit_Bgra8_Hwc_Full_Rgbf16_Full_Chw},
    {opk::RawImagePixelFormat::Bgra,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOps::StretchBlit_Bgra8_Hwc_Full_Rgb8_Full_Hwc},
    {opk::RawImagePixelFormat::Bgra,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOps::StretchBlit_Bgra8_Hwc_Full_Rgbf32_Full_Hwc},
    {opk::RawImagePixelFormat::Bgra,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOps::StretchBlit_Bgra8_Hwc_Full_Rgbf16_Full_Hwc},
    {opk::RawImagePixelFormat::Bgra,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOps::StretchBlit_Bgra8_Hwc_Full_Gray8_Full},
    {opk::RawImagePixelFormat::Bgra,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOps::StretchBlit_Bgra8_Hwc_Full_Grayf32_Full},
    {opk::RawImagePixelFormat::Rgb,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOps::StretchBlit_Rgb8_Hwc_Full_Rgbf32_Full_Chw},
    {opk::RawImagePixelFormat::Rgb,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOps::StretchBlit_Rgb8_Hwc_Full_Rgbf16_Full_Chw},
    {opk::RawImagePixelFormat::Rgb,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOps::StretchBlit_Rgb8_Hwc_Full_Rgb8_Full_Hwc},
    {opk::RawImagePixelFormat::Rgb,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOps::StretchBlit_Rgb8_Hwc_Full_Rgbf32_Full_Hwc},
    {opk::RawImagePixelFormat::Rgb,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOps::StretchBlit_Rgb8_Hwc_Full_Rgbf16_Full_Hwc},
    {opk::RawImagePixelFormat::Rgb,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOps::StretchBlit_Rgb8_Hwc_Full_Gray8_Full},
    {opk::RawImagePixelFormat::Rgb,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOps::StretchBlit_Rgb8_Hwc_Full_Grayf32_Full},
    {opk::RawImagePixelFormat::I420,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsI420::StretchBlit_I420_Full_Rgbf32_Full_Chw},
    {opk::RawImagePixelFormat::I420,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOpsI420::StretchBlit_I420_Full_Rgbf16_Full_Chw},
    {opk::RawImagePixelFormat::I420,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOpsI420::StretchBlit_I420_Full_Rgb8_Full_Hwc},
    {opk::RawImagePixelFormat::I420,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsI420::StretchBlit_I420_Full_Rgbf32_Full_Hwc},
    {opk::RawImagePixelFormat::I420,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOpsI420::StretchBlit_I420_Full_Rgbf16_Full_Hwc},
    {opk::RawImagePixelFormat::I420,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOpsI420::StretchBlit_I420_Full_Gray8_Full},
    {opk::RawImagePixelFormat::I420,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsI420::StretchBlit_I420_Full_Grayf32_Full},
    {opk::RawImagePixelFormat::Nv12,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsNv12::StretchBlit_Nv12_Full_Rgbf32_Full_Chw},
    {opk::RawImagePixelFormat::Nv12,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOpsNv12::StretchBlit_Nv12_Full_Rgbf16_Full_Chw},
    {opk::RawImagePixelFormat::Nv12,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOpsNv12::StretchBlit_Nv12_Full_Rgb8_Full_Hwc},
    {opk::RawImagePixelFormat::Nv12,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsNv12::StretchBlit_Nv12_Full_Rgbf32_Full_Hwc},
    {opk::RawImagePixelFormat::Nv12,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOpsNv12::StretchBlit_Nv12_Full_Rgbf16_Full_Hwc},
    {opk::RawImagePixelFormat::Nv12,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOpsNv12::StretchBlit_Nv12_Full_Gray8_Full},
    {opk::RawImagePixelFormat::Nv12,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsNv12::StretchBlit_Nv12_Full_Grayf32_Full},
    {opk::RawImagePixelFormat::Yuy2,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsYuy2::StretchBlit_Yuy2_Full_Rgbf32_Full_Chw},
    {opk::RawImagePixelFormat::Yuy2,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbChw,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOpsYuy2::StretchBlit_Yuy2_Full_Rgbf16_Full_Chw},
    {opk::RawImagePixelFormat::Yuy2,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOpsYuy2::StretchBlit_Yuy2_Full_Rgb8_Full_Hwc},
    {opk::RawImagePixelFormat::Yuy2,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsYuy2::StretchBlit_Yuy2_Full_Rgbf32_Full_Hwc},
    {opk::RawImagePixelFormat::Yuy2,
     opk::Dtype::Uint8,
     opk::DataKind::ImageRgbHwc,
     opk::Dtype::Float16,
     opk::stdop::preproc::ImageOpsYuy2::StretchBlit_Yuy2_Full_Rgbf16_Full_Hwc},
    {opk::RawImagePixelFormat::Yuy2,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Uint8,
     opk::stdop::preproc::ImageOpsYuy2::StretchBlit_Yuy2_Full_Gray8_Full},
    {opk::RawImagePixelFormat::Yuy2,
     opk::Dtype::Uint8,
     opk::DataKind::ImageGray,
     opk::Dtype::Float32,
     opk::stdop::preproc::ImageOpsYuy2::StretchBlit_Yuy2_Full_Grayf32_Full},
};

bool matchesDestination(const KernelMapping &mapping,
                        const opk::DataKind kind,
                        const opk::Dtype type) {
    const auto mappedKind = kind == opk::DataKind::ImageBgrChw && type == opk::Dtype::Float32
                                ? opk::DataKind::ImageRgbChw
                                : kind;
    return mapping.destinationKind == mappedKind && mapping.destinationType == type;
}

std::string describeConversion(const opk::ImageOpDesc &source,
                               const opk::ImageOpDesc &destination) {
    return fmt::format("{} {} -> {} {}",
                       magic_enum::enum_name(source.format),
                       magic_enum::enum_name(source.type),
                       magic_enum::enum_name(destination.kind),
                       magic_enum::enum_name(destination.type));
}

} // namespace

bool GenericImageTensorBuilder::supportsDestination(const opk::DataKind kind,
                                                    const opk::Dtype type) {
    return std::ranges::any_of(kKernelMappings, [kind, type](const auto &mapping) {
        return matchesDestination(mapping, kind, type);
    });
}

opk::Result<void>
opk::stdop::preproc::GenericImageTensorBuilder::build(const TensorBuilder::Setup &setup) {
    auto source = setup.imageSourceDesc;
    if (setup.imageDestinationDesc.kind == opk::DataKind::ImageBgrChw &&
        setup.imageDestinationDesc.type == opk::Dtype::Float32) {
        // Kernels normalize by colour; model parameters follow output channel order.
        std::swap(source.mean.r, source.mean.b);
        std::swap(source.std.r, source.std.b);
    }
    for (const auto &mapping : kKernelMappings) {
        if (mapping.sourceFormat != source.format || mapping.sourceType != source.type ||
            !matchesDestination(
                mapping, setup.imageDestinationDesc.kind, setup.imageDestinationDesc.type)) {
            continue;
        }

        if (mapping.kernel(source, setup.imageDestinationDesc, opk::Sampling::Nearest)) {
            return {};
        }

        opk::log::error("GenericImageTensorBuilder: conversion kernel failed for {}\n",
                        describeConversion(setup.imageSourceDesc, setup.imageDestinationDesc));
        return tl::unexpected(OPK_ERROR(
            opk::ErrorFlag::InvalidData,
            fmt::format("GenericImageTensorBuilder: conversion kernel failed for {}",
                        describeConversion(setup.imageSourceDesc, setup.imageDestinationDesc))));
    }

    opk::log::error(
        "GenericImageTensorBuilder: unsupported source/destination kind+type conversion: {}\n",
        describeConversion(setup.imageSourceDesc, setup.imageDestinationDesc));
    return tl::unexpected(OPK_ERROR(
        opk::ErrorFlag::InvalidData,
        fmt::format(
            "GenericImageTensorBuilder: unsupported source/destination kind+type conversion: {}",
            describeConversion(setup.imageSourceDesc, setup.imageDestinationDesc))));
}
