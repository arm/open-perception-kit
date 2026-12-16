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

#include "PerceptionPacket.h"
#include "TextDisplay.h"
#include "runtime/Logging.h"
#include "runtime/OpChain.h"
#include "runtime/Tools.h"
#include "runtime/VideoFrame.h"

#include <fmt/core.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

template <typename Payload>
void printPayloadBranch(const open_perception_kit::container::envelope &frameResults,
                        std::size_t &printedPayloads) {
    PerceptionPacket::visitFrameResultsPayloads<Payload>(
        frameResults, [&printedPayloads](const Payload &payload) {
            ++printedPayloads;
            fmt::print("{}\n", TextDisplay::formatText(payload));
        });
}

void printTypedPayloadText(const open_perception_kit::container::envelope &frameResults) {
    std::size_t printedPayloads = 0;

    // The packet has already been validated by the example-local PerceptionPacket helper.
    // From here on the example shows the normal typed SDK consumption pattern:
    // choose a generated payload root type, then run a lambda once for every
    // payload of that type in the envelope.
    printPayloadBranch<open_perception_kit::metadata::FrameIdentityT>(frameResults,
                                                                      printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::FrameContextT>(frameResults, printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::InferenceRegionT>(frameResults,
                                                                        printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::AudioWindowsT>(frameResults, printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::VoiceActivityDetectionsT>(frameResults,
                                                                                printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::TurnDetectionsT>(frameResults,
                                                                       printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::BoxDetectionsT>(frameResults,
                                                                      printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::ObjectTracksT>(frameResults, printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::ClassificationsT>(frameResults,
                                                                        printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::CameraContactsT>(frameResults,
                                                                       printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::PersonPresencesT>(frameResults,
                                                                        printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::ScopedPersonPresencesT>(frameResults,
                                                                              printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::GazeMeasurementsT>(frameResults,
                                                                         printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::SegmentationMasksT>(frameResults,
                                                                          printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::SemanticSegmentationMasksT>(frameResults,
                                                                                  printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::InstanceSegmentationMasksT>(frameResults,
                                                                                  printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::ObjectEmbeddingsT>(frameResults,
                                                                         printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::TrackTracesT>(frameResults, printedPayloads);
    printPayloadBranch<open_perception_kit::metadata::PerformanceMeasurementsT>(frameResults,
                                                                                printedPayloads);

    const auto totalPayloads = frameResults.size();
    if (printedPayloads == 0 && totalPayloads == 0) {
        fmt::print("FrameResults: no payloads\n");
    } else if (printedPayloads < totalPayloads) {
        for (std::size_t i = printedPayloads; i < totalPayloads; ++i) {
            fmt::print("Unknown payload type\n");
        }
    }
}

int writePacket(const char *path, const std::span<const std::uint8_t> packet) {
    std::FILE *const output = std::fopen(path, "wb");
    if (output == nullptr) {
        return errno;
    }
    const int writeError =
        std::fwrite(packet.data(), 1, packet.size(), output) == packet.size() ? 0 : errno;
    if (std::fclose(output) != 0 && writeError == 0) {
        return errno;
    }
    return writeError;
}

void printUsage(const char *programName) {
    fmt::print(stderr,
               "Usage: {} <opchain.json> <image.png|image.jpg|image.jpeg> [--packet-out <file>]\n",
               programName);
}

} // namespace

int main(int argc, char **argv) {
    opk::runtime::setLogLevel(opk::runtime::LogLevel::Error);
    opk::runtime::setLogTargetState(opk::runtime::LogTarget::Stdout, false);
    opk::runtime::setLogTargetState(opk::runtime::LogTarget::Stderr, true);
    opk::runtime::setLogTargetState(opk::runtime::LogTarget::File, false);

    // opchain-exec intentionally has the smallest useful interface for the
    // direct runtime API: one OpChain JSON file and one image file that becomes
    // the synthetic pipelineVideoFrame consumed by existing image opchains.
    constexpr int basicArgCount = 3;
    constexpr int exportArgCount = basicArgCount + 2;
    const bool exportPacket =
        argc == exportArgCount && std::string_view(argv[basicArgCount]) == "--packet-out";
    if (argc != basicArgCount && !exportPacket) {
        printUsage(argv[0]);
        return 2;
    }

    const std::string opchainPath = argv[1];
    const std::string imagePath = argv[2];

    // Tools and VideoFrame are part of the public runtime layer. The example
    // does not construct OpChainContext, Perception, or mediaio objects directly.
    std::size_t width = 0;
    std::size_t height = 0;
    auto bgraPixels = opk::runtime::Tools::loadImageFileBgra(imagePath, width, height);
    if (!bgraPixels) {
        fmt::print(stderr, "{}\n", bgraPixels.error().toString());
        return 1;
    }

    auto frame = opk::runtime::VideoFrame::moveBgra(std::move(*bgraPixels), width, height);
    if (!frame) {
        fmt::print(stderr, "{}\n", frame.error().toString());
        return 1;
    }

    auto opChain = opk::runtime::OpChain::fromJsonFile(opchainPath);
    if (!opChain) {
        fmt::print(stderr, "{}\n", opChain.error().toString());
        return 1;
    }

    // runPacket() returns the serialized Perception envelope bytes. Keeping
    // packet transport separate from typed access lets simple tools relay bytes,
    // while typed consumers decode only at the point where they need semantics.
    auto packet = opChain->runPacket(*frame, "opchain-exec");
    if (!packet) {
        fmt::print(stderr, "{}\n", packet.error().toString());
        return 1;
    }

    // The example-local helper validates the FlatBuffers envelope and checks
    // producer identity before generated SDK payload types are visited.
    auto frameResults = PerceptionPacket::decodeFrameResultsPacket(*packet);
    if (!frameResults) {
        fmt::print(stderr, "{}\n", frameResults.error().toString());
        return 1;
    }

    if (exportPacket) {
        const char *outputPath = argv[exportArgCount - 1];
        if (const int error = writePacket(outputPath, *packet); error != 0) {
            fmt::print(stderr,
                       "Cannot write FrameResults packet to {}: {}\n",
                       outputPath,
                       std::generic_category().message(error));
            return 1;
        }
    }

    // The payload count helps distinguish an actually empty result from a
    // packet that contains payloads this example does not know how to visit.
    fmt::print("Perception packet bytes: {}, payloads={}\n", packet->size(), frameResults->size());
    printTypedPayloadText(*frameResults);
    return 0;
}
