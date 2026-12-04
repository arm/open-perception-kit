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
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;

std::vector<uint8_t> bytes(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

class BilinearModel : public testing::Test {
  protected:
    fs::path assets;
    nlohmann::json oracle;
    void SetUp() override {
        const char *const root = std::getenv("OPK_QUERY_TEST_ASSETS");
        if (!root) {
            GTEST_SKIP() << "Set OPK_QUERY_TEST_ASSETS to qualified real-model oracle fixtures";
        }
        assets = root;
        std::ifstream input(assets / "expected.json");
        ASSERT_TRUE(input.good());
        input >> oracle;
    }
};

} // namespace

TEST_F(BilinearModel, LinearPixelsMatchAuthorAcrossOddAspectRatiosAndChannelLayouts) {
    for (const auto &fixture : oracle["pixel_cases"]) {
        const size_t width = fixture["width"];
        const size_t height = fixture["height"];
        const std::string stem = "pixels-" + std::to_string(fixture["index"].get<int>());
        const auto expected = bytes(assets / (stem + ".f32"));
        for (const bool bgra : {false, true}) {
            const auto pixels = bytes(assets / (stem + (bgra ? ".bgra" : ".rgb")));
            opk::ModelInput input;
            input.shape = opk::Shape(1, 3, 640, 640);
            input.dataKind = opk::DataKind::ImageRgbChw;
            input.keepAspectRatio = true;
            const auto actual = opk::buildBilinearImageTensor(pixels,
                                                              width,
                                                              height,
                                                              width * (bgra ? 4 : 3),
                                                              bgra ? opk::RawImagePixelFormat::Bgra
                                                                   : opk::RawImagePixelFormat::Rgb,
                                                              input);
            ASSERT_TRUE(actual) << actual.error().info;
            ASSERT_EQ(expected.size(), actual->pixels.size() * sizeof(float));
            EXPECT_EQ(std::memcmp(expected.data(), actual->pixels.data(), expected.size()), 0)
                << stem << " bgra=" << bgra;
        }
    }
}
