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
#pragma once

#include "fb/common_generated.h"
#include "opk/Result.h"
#include "opk/Types.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include <set>

namespace opk {

/// Rectangular selection. Parsing happens only on property writes, never per frame.
struct InferenceRegion {
    using Units = open_perception_kit::metadata::CoordinateUnits;

    double x = 0;
    double y = 0;
    double width = 1;
    double height = 1;
    bool explicitlyConfigured = false;
    Units units = Units::Normalized;

    static Result<InferenceRegion> parse(const char *const text) {
        const std::string_view encoded = text ? text : "null";
        const auto invalid = [](const std::string &reason) -> Result<InferenceRegion> {
            return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, "roi: " + reason));
        };
        if (encoded.size() > 4096)
            return invalid("JSON exceeds 4096 bytes");
        std::set<std::string> keys;
        bool duplicate = false;
        try {
            const auto value =
                nlohmann::json::parse(encoded, [&](const int, const auto event, auto &entry) {
                    if (event == nlohmann::json::parse_event_t::key)
                        duplicate |= !keys.insert(entry.template get<std::string>()).second;
                    return true;
                });
            if (value.is_null())
                return InferenceRegion{};
            if (duplicate || !value.is_object() ||
                value.size() != (value.contains("units") ? 5U : 4U))
                return invalid(
                    "expected null or x, y, width, height and optional units, without duplicates");
            auto units = Units::Normalized;
            if (value.contains("units")) {
                if (!value["units"].is_string() ||
                    (value["units"] != "normalized" && value["units"] != "pixels"))
                    return invalid("units must be normalized or pixels");
                if (value["units"] == "pixels")
                    units = Units::Pixels;
            }
            for (const auto *const key : {"x", "y", "width", "height"})
                if (!value.contains(key) || !value[key].is_number() ||
                    !std::isfinite(value[key].template get<double>()))
                    return invalid("fields must be finite numbers");
            const double x = value["x"], y = value["y"];
            const double width = value["width"], height = value["height"];
            const InferenceRegion region{x, y, width, height, true, units};
            if (units == Units::Pixels) {
                const auto bounded = region.resolve(std::numeric_limits<uint32_t>::max(),
                                                    std::numeric_limits<uint32_t>::max());
                if (!bounded)
                    return tl::unexpected(bounded.error());
                return region;
            }
            if (x < 0 || y < 0 || width <= 0 || height <= 0 || width > 1 || height > 1 ||
                x + width > 1 || y + height > 1)
                return invalid("rectangle must be positive and within [0,1]");
            return region;
        } catch (const nlohmann::json::exception &error) {
            return invalid(error.what());
        }
    }

    std::string json() const {
        if (!explicitlyConfigured)
            return "null";
        if (units == Units::Pixels)
            return nlohmann::json{{"x", static_cast<uint32_t>(x)},
                                  {"y", static_cast<uint32_t>(y)},
                                  {"width", static_cast<uint32_t>(width)},
                                  {"height", static_cast<uint32_t>(height)},
                                  {"units", "pixels"}}
                .dump();
        return nlohmann::json{{"x", x}, {"y", y}, {"width", width}, {"height", height}}.dump();
    }

    Result<PixelRect> resolve(const uint32_t frameWidth, const uint32_t frameHeight) const {
        if (units == Units::Pixels) {
            // Check the complete rectangle in double precision before any integer cast.
            for (const auto coordinate : {x, y, width, height})
                if (!std::isfinite(coordinate) || coordinate < 0 ||
                    coordinate > std::numeric_limits<uint32_t>::max() ||
                    std::trunc(coordinate) != coordinate)
                    return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData,
                                                    "roi: pixel fields must be uint32 integers"));
            if (width <= 0 || height <= 0 || x + width > frameWidth || y + height > frameHeight)
                return tl::unexpected(
                    OPK_ERROR(ErrorFlag::InvalidData,
                              "roi: pixel rectangle must be positive and within the source frame"));
            return PixelRect{static_cast<size_t>(x),
                             static_cast<size_t>(y),
                             static_cast<size_t>(width),
                             static_cast<size_t>(height)};
        }
        const auto left = static_cast<size_t>(std::round(x * frameWidth));
        const auto top = static_cast<size_t>(std::round(y * frameHeight));
        const auto right = static_cast<size_t>(std::round((x + width) * frameWidth));
        const auto bottom = static_cast<size_t>(std::round((y + height) * frameHeight));
        const PixelRect rect{left, top, right - left, bottom - top};
        if (rect.isEmpty() || !rect.fitsWithin(frameWidth, frameHeight))
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidData,
                          "roi: selection resolves to an empty or unbounded pixel rectangle"));
        return rect;
    }

    bool sameGeometry(const InferenceRegion &other) const {
        return units == other.units && x == other.x && y == other.y && width == other.width &&
               height == other.height;
    }
};

inline PixelRect intersectPixelRects(const PixelRect &a, const PixelRect &b) {
    const auto left = std::max(a.x, b.x), top = std::max(a.y, b.y);
    const auto right = std::min(a.x + a.width, b.x + b.width);
    const auto bottom = std::min(a.y + a.height, b.y + b.height);
    return {left, top, right > left ? right - left : 0, bottom > top ? bottom - top : 0};
}

// Controller crop semantics: clamp to the receiving frame, truncate origin and
// extent separately, then intersect its ROI. Renderers must use this same basis.
inline PixelRect inferenceCrop(const std::array<double, 4> &projected,
                               const uint32_t frameWidth,
                               const uint32_t frameHeight,
                               const PixelRect &region) {
    const auto left = std::clamp(projected[0], 0.0, static_cast<double>(frameWidth));
    const auto top = std::clamp(projected[1], 0.0, static_cast<double>(frameHeight));
    const auto right =
        std::clamp(projected[0] + projected[2], left, static_cast<double>(frameWidth));
    const auto bottom =
        std::clamp(projected[1] + projected[3], top, static_cast<double>(frameHeight));
    return intersectPixelRects({static_cast<size_t>(left),
                                static_cast<size_t>(top),
                                static_cast<size_t>(right - left),
                                static_cast<size_t>(bottom - top)},
                               region);
}

} // namespace opk
