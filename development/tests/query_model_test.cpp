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
#include "YoloePromptPrepareOp.h"
#include "mediaio/PixelBufferVideoFrame.h"
#include "op/OpChain.h"
#include "opk/BilinearImageTensor.h"
#include "opk/ImageResize.h"
#include "opk/QueryPromptInputs.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <gtest/gtest.h>
#include <limits>
#include <nlohmann/json.hpp>
#include <set>
#include <span>
#include <utility>

namespace {
using namespace open_perception_kit::metadata;
namespace fs = std::filesystem;

std::vector<uint8_t> bytes(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// A compatible provider deliberately independent of the production preparer and its counter.
class SubstituteQueryProvider final : public opk::op::Op,
                                      public opk::PreparedPromptProvider,
                                      public opk::op::PromptFormatSupport {
  public:
    explicit SubstituteQueryProvider(std::shared_ptr<const opk::PreparedPrompt> value)
        : prepared(std::move(value)) {}

    opk::Result<void> configure(const opk::AttributeMap &) override {
        return {};
    }
    opk::Result<void> bind(const size_t, const std::vector<opk::op::Op *> &) override {
        return {};
    }
    opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &) override {
        return opk::op::OpSignal::Continue;
    }
    std::shared_ptr<const opk::PreparedPrompt>
    preparedFor(const std::shared_ptr<const opk::PromptSnapshot> &snapshot,
                const opk::PreparationContract contract) const override {
        return prepared->snapshot == snapshot && prepared->contract == contract ? prepared
                                                                                : nullptr;
    }
    bool acceptsPrompt(const opk::PromptFormat format,
                       const std::string_view inference,
                       const std::string_view source) const override {
        return accepts && format == prepared->snapshot->payload->format() && inference == "yoloe" &&
               source == "pipelineVideoFrame";
    }

    bool accepts = true;

  private:
    const std::shared_ptr<const opk::PreparedPrompt> prepared;
};

class QueryModel : public testing::Test {
  protected:
    fs::path assets;
    nlohmann::json oracle;
    void runQueries(const bool visual);
    void SetUp() override {
        const char *const root = g_getenv("OPK_QUERY_TEST_ASSETS");
        if (!root) {
            GTEST_SKIP() << "Set OPK_QUERY_TEST_ASSETS to qualified real-model oracle fixtures";
        }
        assets = root;
        std::ifstream input(assets / "expected.json");
        ASSERT_TRUE(input.good());
        input >> oracle;
    }
};

TEST_F(QueryModel, PreparationRejectsIncompatibleEncoderGraphs) {
    for (const bool visual : {false, true}) {
        const auto descriptor = opk::op::OpChainDescriptor::fromFile(
            (assets / (visual ? "opchain-visual.json" : "opchain.json")).string());
        ASSERT_TRUE(descriptor);
        opk::python::YoloePromptPrepareOp preparation;
        opk::python::YoloePromptCollectOp collect;
        opk::op::OpRef encoder;
        ASSERT_TRUE(encoder.bind(OPK_QUERY_ONNX_OPS, "Inference"));
        auto attributes = descriptor->ops.at(1).attributes;
        attributes.set(
            "modelDescriptor",
            (assets / (visual ? "model-text-encoder.json" : "model-visual-encoder.json")).string());
        ASSERT_TRUE(encoder->configure(attributes));
        ASSERT_TRUE(preparation.configureFromDescriptor(descriptor->ops.front().attributes,
                                                        descriptor->directory));
        preparation.loopId = encoder->loopId = collect.loopId = 1;
        const auto bound = preparation.bind(0, {&preparation, encoder.operator->(), &collect});
        ASSERT_FALSE(bound);
        EXPECT_EQ(bound.error().flag, opk::ErrorFlag::InvalidData);
        EXPECT_NE(bound.error().info.find(visual ? "Visual encoder requires"
                                                 : "Text encoder does not expose"),
                  std::string::npos);
    }
}

std::shared_ptr<const opk::PromptSnapshot> textPrompt(const std::vector<std::string> &names,
                                                      const uint64_t revision) {
    TextPromptInputsT wire;
    wire.request = std::make_unique<RequestEnvelopeT>();
    wire.request->request_id = UINT64_MAX;
    wire.request->revision = revision;
    wire.request->destination = std::make_unique<RequestDestinationT>();
    wire.request->destination->inference_instance = "yoloe";
    wire.request->destination->source_name = "pipelineVideoFrame";
    wire.payload = std::make_unique<TextPromptPayloadT>();
    for (const auto &name : names) {
        auto group = std::make_unique<TextPromptGroupT>();
        group->group_id = name.size() <= 64 ? "group-" + name : "group-overflow";
        group->description = name;
        wire.payload->groups.push_back(std::move(group));
    }
    flatbuffers::FlatBufferBuilder builder;
    FinishTextPromptInputsBuffer(builder, TextPromptInputs::Pack(builder, &wire));
    uint64_t id = 0;
    uint64_t decodedRevision = 0;
    auto decoded = opk::decodeTextPrompt({builder.GetBufferPointer(), builder.GetSize()},
                                         "native-session",
                                         "yoloe",
                                         "pipelineVideoFrame",
                                         id,
                                         decodedRevision);
    if (!decoded) {
        return nullptr;
    }
    return std::make_shared<const opk::PromptSnapshot>(std::move(*decoded));
}

std::shared_ptr<const opk::PromptSnapshot> visualPrompt(const fs::path &assets,
                                                        const nlohmann::json &references,
                                                        const nlohmann::json &queries,
                                                        const uint64_t revision) {
    VisualPromptInputsT wire;
    wire.request = std::make_unique<RequestEnvelopeT>();
    wire.request->request_id = UINT64_MAX;
    wire.request->revision = revision;
    wire.request->destination = std::make_unique<RequestDestinationT>();
    wire.request->destination->inference_instance = "yoloe";
    wire.request->destination->source_name = "pipelineVideoFrame";
    wire.payload = std::make_unique<VisualPromptPayloadT>();
    for (const auto &reference : references) {
        auto image = std::make_unique<PromptReferenceImageT>();
        image->width = reference["width"];
        image->height = reference["height"];
        image->encoding = PromptReferenceEncoding::RGB8;
        image->pixels = bytes(assets / reference["file"].get<std::string>());
        wire.payload->references.push_back(std::move(image));
    }
    for (const auto &query : queries) {
        auto group = std::make_unique<VisualPromptGroupT>();
        group->group_id = "group-" + query[0].get<std::string>();
        group->reference_index = query[1];
        group->box = std::make_unique<VisualPromptBoxT>();
        group->box->left = query[2][0];
        group->box->top = query[2][1];
        group->box->right = query[2][2];
        group->box->bottom = query[2][3];
        wire.payload->groups.push_back(std::move(group));
    }
    flatbuffers::FlatBufferBuilder builder;
    FinishVisualPromptInputsBuffer(builder, VisualPromptInputs::Pack(builder, &wire));
    uint64_t id = 0;
    uint64_t decodedRevision = 0;
    auto decoded = opk::decodeVisualPrompt({builder.GetBufferPointer(), builder.GetSize()},
                                           "native-session",
                                           "yoloe",
                                           "pipelineVideoFrame",
                                           id,
                                           decodedRevision);
    if (!decoded) {
        return nullptr;
    }
    // Both builder bytes and authored nested image storage disappear on return.
    return std::make_shared<const opk::PromptSnapshot>(std::move(*decoded));
}

// Compare every source pixel to the uncropped, full-canvas interpolation path.
TEST(QueryMask, TinyClippedBoxWithAsymmetricLetterboxMatchesFullReconstruction) {
    const auto prompt = textPrompt({"probe"}, 1);
    ASSERT_TRUE(prompt);
    const auto prepared = std::make_shared<opk::python::YoloePreparedPrompt>(
        prompt, std::vector<std::string>{"group-probe"}, std::vector<float>{});
    SubstituteQueryProvider provider(prepared);
    provider.instanceId = "pack";
    opk::op::OpRef inference;
    ASSERT_TRUE(inference.bind(OPK_QUERY_ONNX_OPS, "Inference"));
    inference->instanceId = "detector";
    opk::python::YoloeInstancePostprocessOp parser;
    opk::AttributeMap attributes;
    attributes.set("preparationInstance", provider.instanceId);
    attributes.set("inferenceInstance", inference->instanceId);
    ASSERT_TRUE(parser.configure(attributes));
    ASSERT_TRUE(parser.bind(2, {&provider, inference.operator->(), &parser}));

    constexpr size_t anchors = 8400;
    constexpr size_t prototypeSide = 160;
    constexpr size_t canvas = 640;
    // Box [-1,161,7,167) crosses the left edge and covers exactly two prototype cells.
    std::vector<float> prediction(37 * anchors);
    prediction[0] = 3;
    prediction[anchors] = 164;
    prediction[2 * anchors] = 8;
    prediction[3 * anchors] = 6;
    prediction[4 * anchors] = prediction[5 * anchors] = 1;
    std::vector<float> prototypes(32 * prototypeSide * prototypeSide, 1.0F);
    prototypes[41 * prototypeSide + 1] = -0.5F;
    opk::op::OpChainContext context;
    open_perception_kit::FrameResults results;
    context.frameResults = &results;
    context.inferencePrompt = prompt;
    context.inferenceInfo.parentId = 1;
    context.inferenceInfo.image = {.width = 321,
                                   .height = 160,
                                   .modelWidth = canvas,
                                   .modelHeight = canvas,
                                   .letterboxTop = 160,
                                   .letterboxBottom = 161,
                                   .frameId = 1,
                                   .frameWidth = 321,
                                   .frameHeight = 160};
    context.inferenceOutputTensorCount = 2;
    context.inferenceOutputTensors[0] = opk::TensorView(prediction.data(),
                                                        prediction.size() * sizeof(float),
                                                        opk::Shape(1, 37, int{anchors}),
                                                        opk::Dtype::Float32,
                                                        1,
                                                        0);
    context.inferenceOutputTensors[1] =
        opk::TensorView(prototypes.data(),
                        prototypes.size() * sizeof(float),
                        opk::Shape(1, 32, int{prototypeSide}, int{prototypeSide}),
                        opk::Dtype::Float32,
                        1,
                        0);
    ASSERT_TRUE(parser.process(context));
    const auto masks = results.get<InstanceSegmentationMasksT>();
    ASSERT_TRUE(masks);
    ASSERT_EQ((*masks)->masks.size(), 1U);

    std::vector<float> plane(prototypeSide * prototypeSide);
    plane[41 * prototypeSide] = 1;
    plane[41 * prototypeSide + 1] = -0.5F;
    const auto full = opk::resizeBilinear(plane, prototypeSide, prototypeSide, canvas, canvas);
    ASSERT_TRUE(full);
    const auto &image = context.inferenceInfo.image;
    std::vector<uint8_t> expected(image.width * image.height);
    for (size_t y = 0; y < image.height; ++y) {
        const size_t row = image.letterboxTop +
                           y * (canvas - image.letterboxTop - image.letterboxBottom) / image.height;
        for (size_t x = 0; x < image.width; ++x) {
            expected[y * image.width + x] = (*full)[row * canvas + x * canvas / image.width] > 0;
        }
    }
    ASSERT_NE(std::ranges::find(expected, uint8_t{1}), expected.end());
    EXPECT_EQ((*masks)->masks.front()->bitmap->pixels, expected);
}

TEST_F(QueryModel, ActualTextEncoderDetectorParserAndRevisionCache) {
    runQueries(false);
}

TEST_F(QueryModel, ActualVisualEncoderCrossImageGroupsAndReferenceOwnership) {
    runQueries(true);
}

void loadQueryChain(const fs::path &file,
                    opk::op::OpChain &chain,
                    std::vector<opk::op::Op *> &operations) {
    const auto descriptor = opk::op::OpChainDescriptor::fromFile(file.string());
    ASSERT_TRUE(descriptor) << descriptor.error().info;
    for (const auto &entry : descriptor->ops) {
        const auto slash = entry.id.find('/');
        const auto library = entry.id.substr(0, slash);
        const auto operation = entry.id.substr(slash + 1);
        const fs::path path = library == "opk-python-ops" ? OPK_QUERY_PYTHON_OPS
                              : library == "opk-onnx-ops" ? OPK_QUERY_ONNX_OPS
                                                          : OPK_QUERY_STD_OPS;
        opk::op::OpRef reference;
        const auto loaded = reference.bind(path.string(), operation);
        ASSERT_TRUE(loaded) << loaded.error().info;
        reference->instanceId = entry.instanceId;
        reference->loopId = entry.loopId.value_or(0);
        reference->libName = library;
        reference->opName = operation;
        const auto configured =
            reference->configureFromDescriptor(entry.attributes, descriptor->directory);
        ASSERT_TRUE(configured) << configured.error().info;
        EXPECT_TRUE(reference->supportsStageRole(entry.role));
        if (entry.role == opk::op::StageRole::Inference) {
            EXPECT_FALSE(reference->supportsStageRole(opk::op::StageRole::IntermediateProcess));
        }
        if (operation == "YoloePromptPrepare") {
            EXPECT_FALSE(reference->supportsStageRole(opk::op::StageRole::ImagePreprocess));
            EXPECT_FALSE(reference->supportsStageRole(opk::op::StageRole::Postprocess));
        }
        operations.push_back(reference.operator->());
        chain.add(reference);
    }
    const auto binding = chain.bind();
    ASSERT_TRUE(binding) << binding.error().info;
}

void checkQueryResults(const open_perception_kit::FrameResults &results,
                       const fs::path &assets,
                       const nlohmann::json &fixture,
                       const uint32_t width,
                       const uint32_t height,
                       const uint64_t revision) {
    const auto boxes = results.get<BoxDetectionsT>();
    const auto masks = results.get<InstanceSegmentationMasksT>();
    const auto association = results.get<PromptAssociationT>();
    ASSERT_TRUE(boxes);
    ASSERT_TRUE(masks);
    ASSERT_TRUE(association);
    EXPECT_EQ((*association)->request->revision, revision);
    EXPECT_EQ((*association)->request->request_id, UINT64_MAX);
    EXPECT_EQ((*association)->session_id, "native-session");
    ASSERT_EQ((*boxes)->detections.size(), fixture["boxes"].size());
    ASSERT_EQ((*masks)->masks.size(), fixture["boxes"].size());
    EXPECT_EQ((*association)->matches.size(), 2 * fixture["boxes"].size());
    std::set<uint64_t> identities;
    for (size_t detection = 0; detection < fixture["boxes"].size(); ++detection) {
        const auto &actual = *(*boxes)->detections[detection];
        const auto &expected = fixture["boxes"][detection];
        const auto projected = open_perception_kit::projectBoundingBox(*actual.box, width, height);
        ASSERT_TRUE(projected);
        EXPECT_NEAR((*projected)[0], expected[0].get<float>(), 0.1);
        EXPECT_NEAR((*projected)[1], expected[1].get<float>(), 0.1);
        EXPECT_NEAR((*projected)[0] + (*projected)[2], expected[2].get<float>(), 0.1);
        EXPECT_NEAR((*projected)[1] + (*projected)[3], expected[3].get<float>(), 0.1);
        EXPECT_NEAR(actual.confidence, expected[4].get<float>(), 1e-5);
        EXPECT_FALSE(actual.class_id.has_value());
        const auto expectedMask = bytes(assets / (fixture["mask_prefix"].get<std::string>() +
                                                  std::to_string(detection) + ".bin"));
        const auto &mask = *(*masks)->masks[detection];
        ASSERT_TRUE(mask.bitmap);
        EXPECT_FALSE(mask.class_id.has_value());
        ASSERT_EQ(mask.bitmap->pixels.size(), expectedMask.size());
        size_t intersection = 0;
        size_t unionCount = 0;
        for (size_t pixel = 0; pixel < expectedMask.size(); ++pixel) {
            intersection += expectedMask[pixel] != 0 && mask.bitmap->pixels[pixel] != 0;
            unionCount += expectedMask[pixel] != 0 || mask.bitmap->pixels[pixel] != 0;
        }
        EXPECT_GE(unionCount ? static_cast<double>(intersection) / unionCount : 1.0, 0.995);
        for (const uint64_t object : {actual.object->id, mask.object->id}) {
            EXPECT_TRUE(identities.insert(object).second);
            const auto found =
                std::find_if((*association)->matches.begin(),
                             (*association)->matches.end(),
                             [&](const auto &match) { return match->object_id == object; });
            ASSERT_NE(found, (*association)->matches.end());
            EXPECT_EQ((*found)->group_id,
                      "group-" + fixture["names"][expected[5].get<int>()].get<std::string>());
        }
    }
}

TEST_F(QueryModel, CombinedSwitchesEncodersAndPreservesDetectorResults) {
    opk::op::OpChain chain;
    std::vector<opk::op::Op *> ops;
    ASSERT_NO_FATAL_FAILURE(loadQueryChain(assets / "opchain-combined.json", chain, ops));
    ASSERT_EQ(chain.promptCapabilities("yoloe", "pipelineVideoFrame").size(), 2U);
    const auto *const text = ops.at(0)->as<opk::python::YoloePromptPrepareOp>();
    const auto *const visual = ops.at(3)->as<opk::python::YoloePromptPrepareOp>();
    ASSERT_TRUE(text && visual);
    nlohmann::json visualOracle;
    std::ifstream(assets / "expected-visual.json") >> visualOracle;
    // Normalized corners can be valid even when no 80-grid sample is covered.
    auto tinyQueries = visualOracle.at("cases").at(0).at("queries");
    tinyQueries[0][2] = {0.501, 0.501, 0.502, 0.502};
    const auto tiny = visualPrompt(assets, visualOracle.at("references"), tinyQueries, 42);
    ASSERT_TRUE(tiny);
    EXPECT_FALSE(chain.validatePromptEdit(*tiny));
    opk::op::OpChainContext context;
    context.inferenceInfo.inferElementId = "native";
    std::shared_ptr<const opk::PromptSnapshot> lastVisual;
    size_t textRuns = 0;
    size_t visualRuns = 0;
    for (uint64_t revision = 1; revision <= 3; ++revision) {
        const bool useVisual = revision == 2;
        const auto &expected = useVisual ? visualOracle : oracle;
        const auto &fixture = expected.at("cases").at(useVisual ? 3 : (revision == 1 ? 0 : 1));
        const uint32_t width = expected.at("width");
        const uint32_t height = expected.at("height");
        context.videoFrames["pipelineVideoFrame"] = opk::mediaio::PixelBufferVideoFrame::take(
            bytes(assets / (useVisual ? "visual-target.bgra" : "target.bgra")),
            width,
            height,
            opk::RawImagePixelFormat::Bgra);
        if (useVisual) {
            context.prompt =
                visualPrompt(assets, expected.at("references"), fixture.at("queries"), revision);
            lastVisual = context.prompt;
            visualRuns += fixture.at("encodings").get<size_t>();
        } else {
            context.prompt =
                textPrompt(fixture.at("names").get<std::vector<std::string>>(), revision);
            ++textRuns;
        }
        ASSERT_TRUE(context.prompt);
        for (int frame = 0; frame < 2; ++frame) {
            open_perception_kit::FrameResults results;
            context.frameResults = &results;
            const auto executed = chain.execute(context);
            ASSERT_TRUE(executed) << executed.error().info;
            EXPECT_EQ(text->encoderBatchCount(), textRuns);
            EXPECT_EQ(visual->encoderBatchCount(), visualRuns);
            ASSERT_NO_FATAL_FAILURE(
                checkQueryResults(results, assets, fixture, width, height, revision));
        }
    }
    const std::weak_ptr<const opk::PromptSnapshot> lastRevision = context.prompt;
    context.prompt.reset();
    open_perception_kit::FrameResults cancelled;
    context.frameResults = &cancelled;
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(context.inferencePrompt);
    EXPECT_TRUE(lastRevision.expired());
    EXPECT_FALSE(cancelled.get<PromptAssociationT>());
    EXPECT_FALSE(visual->preparedFor(lastVisual, opk::python::YoloePreparationContract));
    EXPECT_EQ(text->encoderBatchCount(), textRuns);
    EXPECT_EQ(visual->encoderBatchCount(), visualRuns);

    // Even a repeated provider name would select the same format twice.
    auto descriptor =
        opk::op::OpChainDescriptor::fromFile((assets / "opchain-combined.json").string());
    ASSERT_TRUE(descriptor);
    auto &attributes = descriptor->ops.at(8).attributes;
    attributes.setArray("preparationInstances", {"prepareText"});
    ASSERT_TRUE(ops.at(8)->configure(attributes));
    auto *const resizable = ops.at(9)->as<opk::op::OpInterfaceResizableInput>();
    ASSERT_NE(resizable, nullptr);
    ASSERT_TRUE(resizable->resizeInputTensor(1, opk::Shape(1, 2, 512), opk::Dtype::Float32, 4096));
    ASSERT_TRUE(chain.bind());
    EXPECT_TRUE(chain.acceptsPrompt(opk::TextPromptFormat, "yoloe", "pipelineVideoFrame"));
    EXPECT_FALSE(chain.acceptsPrompt(opk::VisualPromptFormat, "yoloe", "pipelineVideoFrame"));
    EXPECT_EQ(chain.promptCapabilities("yoloe", "pipelineVideoFrame").size(), 1U);
    const auto partial = opk::InferenceRegion::parse(R"({"x":0,"y":0,"width":0.5,"height":1})");
    ASSERT_TRUE(partial);
    EXPECT_FALSE(chain.validateInferenceRegion(*partial, 640, 480));
    EXPECT_TRUE(chain.validateInferenceRegion(opk::InferenceRegion{}, 640, 480));

    attributes.setArray("preparationInstances", {"prepareText", "prepareText"});
    ASSERT_TRUE(ops.at(8)->configure(attributes));
    const auto ambiguous = chain.bind();
    ASSERT_FALSE(ambiguous);
    EXPECT_NE(ambiguous.error().info.find("Ambiguous preparation format"), std::string::npos);
}

void checkFullMaskBudget(opk::op::Op &parser,
                         opk::op::OpChainContext context,
                         const std::span<float> predictions,
                         const size_t anchors) {
    // Move all nine boxes onto the image. Eight complete 4K masks fit in 64 MiB.
    for (size_t anchor = 0; anchor < 9; ++anchor) {
        predictions[anchors + anchor] = 320;
        predictions[4 * anchors + anchor] = 1.0F - static_cast<float>(anchor) / 100.0F;
    }
    open_perception_kit::FrameResults crowded;
    context.frameResults = &crowded;
    ASSERT_TRUE(parser.process(context));
    const auto keptBoxes = crowded.get<BoxDetectionsT>();
    const auto keptMasks = crowded.get<InstanceSegmentationMasksT>();
    const auto keptGroups = crowded.get<PromptAssociationT>();
    ASSERT_TRUE(keptBoxes && keptMasks && keptGroups);
    ASSERT_EQ((*keptBoxes)->detections.size(), 8);
    ASSERT_EQ((*keptMasks)->masks.size(), 8);
    ASSERT_EQ((*keptGroups)->matches.size(), 16);
    for (size_t i = 0; i < 8; ++i) {
        EXPECT_EQ((*keptBoxes)->detections[i]->confidence, predictions[4 * anchors + i]);
        EXPECT_EQ((*keptGroups)->matches[2 * i]->object_id,
                  (*keptBoxes)->detections[i]->object->id);
        EXPECT_EQ((*keptGroups)->matches[2 * i + 1]->object_id, (*keptMasks)->masks[i]->object->id);
    }
}

void QueryModel::runQueries(const bool visual) {
    if (visual) {
        std::ifstream input(assets / "expected-visual.json");
        ASSERT_TRUE(input.good());
        input >> oracle;
    }
    opk::op::OpChain chain;
    std::vector<opk::op::Op *> operations;
    ASSERT_NO_FATAL_FAILURE(loadQueryChain(
        assets / (visual ? "opchain-visual.json" : "opchain.json"), chain, operations));
    const auto *const encoder = operations.front()->as<opk::python::YoloePromptPrepareOp>();
    auto *const parser = operations.back();
    ASSERT_NE(encoder, nullptr);
    ASSERT_NE(parser, nullptr);
    const auto capabilities = chain.promptCapabilities("yoloe", "pipelineVideoFrame");
    ASSERT_EQ(capabilities.size(), 1);
    EXPECT_EQ(capabilities[0].limits.maxGroups, opk::MaxQueryPromptGroups);
    EXPECT_TRUE(chain.promptCapabilities("other", "pipelineVideoFrame").empty());
    auto conflictingWriters = operations;
    conflictingWriters.insert(conflictingWriters.begin() + 5, operations[5]);
    EXPECT_FALSE(operations[4]->bind(4, conflictingWriters));
    ASSERT_TRUE(chain.bind());
    const uint32_t width = oracle["width"];
    const uint32_t height = oracle["height"];
    std::shared_ptr<opk::mediaio::VideoFrame> frame = opk::mediaio::PixelBufferVideoFrame::take(
        bytes(assets / (visual ? "visual-target.bgra" : "target.bgra")),
        width,
        height,
        opk::RawImagePixelFormat::Bgra);
    ASSERT_TRUE(frame);
    opk::op::OpChainContext context;
    context.videoFrames["pipelineVideoFrame"] = frame;
    context.inferenceInfo.inferElementId = "native";
    std::shared_ptr<const opk::PromptSnapshot> first;
    size_t encodings = 0;
    for (size_t index = 0; index < oracle["cases"].size(); ++index) {
        const auto &fixture = oracle["cases"][index];
        const auto prompt =
            visual ? visualPrompt(assets, oracle["references"], fixture["queries"], index + 1)
                   : textPrompt(fixture["names"].get<std::vector<std::string>>(), index + 1);
        ASSERT_TRUE(prompt);
        if (!first) {
            first = prompt;
        }
        context.prompt = prompt;
        for (int repeat = 0; repeat < 2; ++repeat) {
            open_perception_kit::FrameResults results;
            context.frameResults = &results;
            const auto execution = chain.execute(context);
            ASSERT_TRUE(execution) << execution.error().info;
            if (repeat == 0) {
                encodings += visual ? fixture["encodings"].get<size_t>() : 1;
            }
            EXPECT_EQ(encoder->encoderBatchCount(), encodings);
            ASSERT_EQ(context.inferencePrompt, prompt);
            if (visual) {
                const auto prepared =
                    std::dynamic_pointer_cast<const opk::python::YoloePreparedPrompt>(
                        encoder->preparedFor(prompt, opk::python::YoloePreparationContract));
                ASSERT_TRUE(prepared);
                const auto expected =
                    bytes(assets / ("visual-features-" + std::to_string(index) + ".f32"));
                ASSERT_EQ(expected.size(), prepared->conditioning.size() * sizeof(float));
                for (size_t feature = 0; feature < prepared->conditioning.size(); ++feature) {
                    float value;
                    std::memcpy(&value, expected.data() + feature * sizeof(float), sizeof(float));
                    EXPECT_NEAR(prepared->conditioning[feature], value, 2e-4);
                }
            }
            ASSERT_NO_FATAL_FAILURE(
                checkQueryResults(results, assets, fixture, width, height, index + 1));
        }
    }
    // One-entry cache: a still-owned older revision is correctly re-encoded after eviction.
    open_perception_kit::FrameResults lateResults;
    context.frameResults = &lateResults;
    context.prompt = first;
    ASSERT_TRUE(chain.execute(context));
    EXPECT_EQ(encoder->encoderBatchCount(), ++encodings);
    const auto late = lateResults.get<PromptAssociationT>();
    ASSERT_TRUE(late);
    EXPECT_EQ((*late)->request->revision, 1);
    {
        const auto prepared = encoder->preparedFor(first, opk::python::YoloePreparationContract);
        ASSERT_TRUE(prepared);
        SubstituteQueryProvider substitute(prepared);
        substitute.instanceId = operations[0]->instanceId;
        auto substituted = operations;
        substituted[0] = &substitute;
        substitute.accepts = false;
        EXPECT_FALSE(operations[5]->bind(5, substituted));
        substitute.accepts = true;
        ASSERT_TRUE(operations[5]->bind(5, substituted));
        ASSERT_TRUE(parser->bind(7, substituted));
        ASSERT_TRUE(operations[5]->process(context));
        EXPECT_EQ(context.inputsReadyForPrompt, first);
        context.inputsReadyForPrompt.reset();
        open_perception_kit::FrameResults substitutedResults;
        context.frameResults = &substitutedResults;
        ASSERT_TRUE(parser->process(context));
        const auto association = substitutedResults.get<PromptAssociationT>();
        ASSERT_TRUE(association);
        EXPECT_EQ((*association)->request->revision, first->revision());
        EXPECT_EQ((*association)->matches.size(), (*late)->matches.size());
        ASSERT_TRUE(chain.bind());
    }
    const auto originalPrediction = context.inferenceOutputTensors[0];
    const auto originalPrototype = context.inferenceOutputTensors[1];
    constexpr size_t anchors = 8400;
    std::vector<float> malformed(37 * anchors);
    context.inferenceOutputTensors[0] = opk::TensorView(malformed.data(),
                                                        malformed.size() * sizeof(float),
                                                        opk::Shape(1, 37, 8400),
                                                        opk::Dtype::Float32,
                                                        1,
                                                        0);
    {
        // Nine full-resolution 4K masks would exceed the budget. All nine boxes
        // fall in the top letterbox border, so this result owns zero mask bytes.
        const auto originalImage = context.inferenceInfo.image;
        auto &image = context.inferenceInfo.image;
        image.width = image.frameWidth = 3840;
        image.height = image.frameHeight = 2160;
        image.letterboxLeft = image.letterboxRight = 0;
        image.letterboxTop = image.letterboxBottom = 140;
        for (size_t anchor = 0; anchor < 9; ++anchor) {
            malformed[anchor] = static_cast<float>(10 * anchor + 1);
            malformed[anchors + anchor] = 1;
            malformed[2 * anchors + anchor] = 1;
            malformed[3 * anchors + anchor] = 1;
            malformed[4 * anchors + anchor] = 1;
        }
        open_perception_kit::FrameResults clipped;
        context.frameResults = &clipped;
        ASSERT_TRUE(parser->process(context));
        const auto masks = clipped.get<InstanceSegmentationMasksT>();
        ASSERT_TRUE(masks);
        EXPECT_TRUE((*masks)->masks.empty());

        ASSERT_NO_FATAL_FAILURE(checkFullMaskBudget(*parser, context, malformed, anchors));
        context.inferenceInfo.image = originalImage;
    }
    {
        // At IoU 7/10 the second box survives; its identical duplicate is suppressed.
        // Both areas overflow float even though the coordinates are finite.
        std::fill(malformed.begin(), malformed.end(), 0.0F);
        constexpr float scale = 0x1p80F;
        for (size_t anchor = 0; anchor < 3; ++anchor) {
            malformed[2 * anchors + anchor] = (anchor == 0 ? 10.0F : 7.0F) * scale;
            malformed[3 * anchors + anchor] = scale;
            malformed[4 * anchors + anchor] = 1.0F;
        }
        open_perception_kit::FrameResults suppressed;
        context.frameResults = &suppressed;
        ASSERT_TRUE(parser->process(context));
        const auto boxes = suppressed.get<BoxDetectionsT>();
        ASSERT_TRUE(boxes);
        EXPECT_EQ((*boxes)->detections.size(), 2);
    }
    for (size_t value = 0; value < malformed.size(); ++value) {
        malformed[value] = originalPrediction.get(value);
    }
    for (int failure = 0; failure < 3; ++failure) {
        open_perception_kit::FrameResults failedResults;
        context.frameResults = &failedResults;
        if (failure == 0) {
            context.inferenceOutputTensors[0] = opk::TensorView(malformed.data(),
                                                                malformed.size() * sizeof(float),
                                                                opk::Shape(1, 1, 1),
                                                                opk::Dtype::Float32,
                                                                1,
                                                                0);
        } else {
            malformed[4 * anchors] = failure == 1 ? std::numeric_limits<float>::quiet_NaN() : 1.0F;
            if (failure == 2) {
                malformed[0] = std::numeric_limits<float>::max();
                malformed[2 * anchors] = std::numeric_limits<float>::max();
            }
            context.inferenceOutputTensors[0] = opk::TensorView(malformed.data(),
                                                                malformed.size() * sizeof(float),
                                                                opk::Shape(1, 37, 8400),
                                                                opk::Dtype::Float32,
                                                                1,
                                                                0);
        }
        EXPECT_FALSE(parser->process(context));
        EXPECT_EQ(failedResults.count<BoxDetectionsT>(), 0);
        EXPECT_EQ(failedResults.count<InstanceSegmentationMasksT>(), 0);
        EXPECT_EQ(failedResults.count<PromptAssociationT>(), 0);
    }
    context.inferenceOutputTensors[0] = originalPrediction;
    std::vector<float> badPrototype(size_t{32} * 160 * 160,
                                    std::numeric_limits<float>::quiet_NaN());
    context.inferenceOutputTensors[1] = opk::TensorView(badPrototype.data(),
                                                        badPrototype.size() * sizeof(float),
                                                        opk::Shape(1, 32, 160, 160),
                                                        opk::Dtype::Float32,
                                                        1,
                                                        0);
    open_perception_kit::FrameResults failedMasks;
    context.frameResults = &failedMasks;
    EXPECT_FALSE(parser->process(context));
    EXPECT_EQ(failedMasks.count<BoxDetectionsT>(), 0);
    EXPECT_EQ(failedMasks.count<InstanceSegmentationMasksT>(), 0);
    EXPECT_EQ(failedMasks.count<PromptAssociationT>(), 0);
    context.inferenceOutputTensors[1] = originalPrototype;
    if (!visual) {
        std::string excessive;
        for (int token = 0; token < 76; ++token) {
            excessive += "a ";
        }
        context.prompt = textPrompt({excessive}, 10);
        ASSERT_TRUE(context.prompt);
        open_perception_kit::FrameResults rejectedResults;
        context.frameResults = &rejectedResults;
        EXPECT_FALSE(chain.execute(context));
        EXPECT_FALSE(context.inferencePrompt);
        EXPECT_FALSE(rejectedResults.get<PromptAssociationT>());
        EXPECT_EQ(encoder->encoderBatchCount(), encodings);
    } else {
        const auto retainedPrepared =
            encoder->preparedFor(first, opk::python::YoloePreparationContract);
        ASSERT_TRUE(retainedPrepared);
        // Fail the second reference after a successful first encoder call: publish no partial
        // state.
        const nlohmann::json invalidQueries = {{"person", 0, {0.05, 0.35, 0.30, 0.85}},
                                               {"tiny", 1, {0.001, 0.001, 0.0011, 0.0011}}};
        context.prompt = visualPrompt(assets, oracle["references"], invalidQueries, 10);
        ASSERT_TRUE(context.prompt);
        open_perception_kit::FrameResults rejectedResults;
        context.frameResults = &rejectedResults;
        EXPECT_FALSE(chain.execute(context));
        EXPECT_FALSE(context.inferencePrompt);
        EXPECT_FALSE(rejectedResults.get<PromptAssociationT>());
        EXPECT_FALSE(encoder->preparedFor(context.prompt, opk::python::YoloePreparationContract));
        EXPECT_FALSE(encoder->preparedFor(first, opk::python::YoloePreparationContract));
        EXPECT_EQ(encoder->encoderBatchCount(), ++encodings);
        EXPECT_EQ(retainedPrepared->snapshot, first);
        EXPECT_EQ(
            std::dynamic_pointer_cast<const opk::python::YoloePreparedPrompt>(retainedPrepared)
                ->groupIds.front(),
            "group-person");
        context.prompt = textPrompt({"person"}, 11);
        EXPECT_FALSE(chain.execute(context));
        EXPECT_EQ(encoder->encoderBatchCount(), encodings);
        EXPECT_FALSE(rejectedResults.get<PromptAssociationT>());
    }
    open_perception_kit::FrameResults emptyResults;
    context.frameResults = &emptyResults;
    const std::weak_ptr<const opk::PromptPayload> released = first->payload;
    first.reset();
    context.prompt.reset();
    ASSERT_TRUE(chain.execute(context));
    EXPECT_FALSE(context.inferencePrompt);
    EXPECT_FALSE(emptyResults.get<PromptAssociationT>());
    EXPECT_TRUE(released.expired());
}
} // namespace
