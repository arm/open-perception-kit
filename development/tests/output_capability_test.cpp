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
#include "op/Op.h"
#include "op/OpChain.h"
#include "op/OpRef.h"
#include "opk/InputBindings.h"
#include <array>
#include <gtest/gtest.h>
#include <stdexcept>

namespace {
using namespace open_perception_kit::metadata;
using opk::outputCapability;

TEST(OutputCapabilities, ParsersAdvertiseOnlySdkPayloadTypes) {
    const std::array outputs = {
        std::pair{"CameraContactParser", outputCapability<CameraContactsT>()},
        std::pair{"DummyParser", opk::OutputCapability{}},
        std::pair{"GazeDetectionParser", outputCapability<GazeMeasurementsT>()},
        std::pair{"ImageNetClassificationParser", outputCapability<ClassificationsT>()},
        std::pair{"KeywordClassificationParser", outputCapability<ClassificationsT>()},
        std::pair{"ModNetSegmentationParser", outputCapability<SegmentationMasksT>()},
        std::pair{"ObjectEmbeddingParser", outputCapability<ObjectEmbeddingsT>()},
        std::pair{"PaddleOcrDetectionParser", outputCapability<SegmentationMasksT>()},
        std::pair{"PaddleOcrDbDetectionParser", outputCapability<BoxDetectionsT>()},
        std::pair{"PaddleOcrRecognitionParser", outputCapability<ClassificationsT>()},
        std::pair{"PersonClassificationParser", outputCapability<PersonPresencesT>()},
        std::pair{"RvmParser", outputCapability<SegmentationMasksT>()},
        std::pair{"RetinaFaceParser", outputCapability<BoxDetectionsT>()},
        std::pair{"ScrfdParser", outputCapability<BoxDetectionsT>()},
        std::pair{"SileroVadParser", outputCapability<VoiceActivityDetectionsT>()},
        std::pair{"VoiceActivityParser", outputCapability<VoiceActivityDetectionsT>()},
        std::pair{"SmartTurnParser", outputCapability<TurnDetectionsT>()},
        std::pair{"UltrafaceParser", outputCapability<BoxDetectionsT>()},
        std::pair{"YoloParser", outputCapability<BoxDetectionsT>()},
        std::pair{"YoloXParser", outputCapability<BoxDetectionsT>()},
        std::pair{"Yolo26InstanceSegmentationParser",
                  outputCapability<InstanceSegmentationMasksT>()},
        std::pair{"Yolo26SemanticSegmentationParser",
                  outputCapability<SemanticSegmentationMasksT>()},
    };
    opk::op::OpRef op;
    ASSERT_TRUE(op.bind(OPK_STDOPS_PATH, "GenericPostprocess"));
    const auto *provider = op->as<opk::op::OpInterfacePostprocessor>();
    ASSERT_NE(provider, nullptr);
    for (const auto &[parser, output] : outputs) {
        opk::AttributeMap attrs;
        ASSERT_TRUE(op->configure(attrs.set("parser", parser)));
        auto expected = output.payloadType.empty() ? std::vector<opk::OutputCapability>{}
                                                   : std::vector<opk::OutputCapability>{output};
        if (std::string_view(parser) == "KeywordClassificationParser")
            expected.push_back(outputCapability<AudioWindowsT>());
        if (std::string_view(parser) == "PersonClassificationParser")
            expected.push_back(outputCapability<ScopedPersonPresencesT>());
        EXPECT_EQ(provider->getProvidedOutputs(), expected);
        if (!output.payloadType.empty())
            EXPECT_TRUE(opk::isKnownPayloadType(output.payloadType));
    }
    EXPECT_FALSE(opk::isKnownPayloadType("humanFace"));
}

TEST(OutputCapabilities, ConnectionsRequireBothExactProducerAndPayload) {
    const auto boxes = outputCapability<BoxDetectionsT>().payloadType;
    EXPECT_TRUE(opk::provides({boxes, "one/output"}, {boxes, "one/output"}));
    EXPECT_FALSE(opk::provides({boxes, "one/output"}, {boxes, "two/output"}));
    EXPECT_FALSE(opk::provides({boxes, "one/output"}, {boxes, ""}));
    EXPECT_FALSE(opk::provides({boxes, "one/output"},
                               {outputCapability<ClassificationsT>().payloadType, "one/output"}));
    EXPECT_FALSE(opk::parseProducerIds("genericObject"));
    EXPECT_FALSE(opk::parseProducerIds("[\"same\",\"same\"]"));
    EXPECT_TRUE(opk::parseProducerIds("[]").has_value());
    EXPECT_FALSE(opk::parseInputBindings(
        R"([{"consumerId":"crop","inputId":"input","payloadType":"humanFace","producerId":"one"}])"));
}

TEST(OutputCapabilities, LocalConnectionsDoNotCollapseSameTypePublishers) {
    opk::op::OpRef first, second, controller;
    ASSERT_TRUE(first.bind(OPK_STDOPS_PATH, "GenericPostprocess"));
    ASSERT_TRUE(second.bind(OPK_STDOPS_PATH, "GenericPostprocess"));
    ASSERT_TRUE(controller.bind(OPK_STDOPS_PATH, "InferenceController"));
    first->instanceId = "first";
    second->instanceId = "second";
    controller->instanceId = "crop";
    opk::AttributeMap parser, source;
    ASSERT_TRUE(first->configure(parser.set("parser", "YoloParser")));
    ASSERT_TRUE(second->configure(parser.set("parser", "RetinaFaceParser")));
    ASSERT_TRUE(controller->configure(source.set("sourceOp", "first")));
    auto *const consumer = controller.get();
    opk::op::OpChain chain;
    chain.add(first);
    chain.add(second);
    chain.add(controller);
    ASSERT_TRUE(chain.bind());
    EXPECT_EQ(chain.membersSupportingDetectionFilter(), std::vector<std::string>{"crop"});
    const auto boxes = outputCapability<BoxDetectionsT>().payloadType;
    EXPECT_EQ(chain.getProvidedOutputs("infer"),
              (std::vector<opk::OutputReference>{
                  {boxes, "infer/first"},
                  {boxes, "infer/second"},
                  {outputCapability<FilteredDetectionsT>().payloadType, "infer/crop"}}));
    EXPECT_TRUE(chain.getRequiredInputs("infer").empty());
    EXPECT_FALSE(chain.validateInputBindings({{"crop", "input", boxes, "other/output"}}));
    source.clear();
    ASSERT_TRUE(consumer->configure(source.set("sourceProducer", "")));
    EXPECT_EQ(chain.membersSupportingDetectionFilter(), std::vector<std::string>{"crop"});
    EXPECT_EQ(chain.getRequiredInputs("infer"),
              (std::vector<opk::InputBinding>{{"crop", "input", boxes, ""}}));
    const std::vector<opk::InputBinding> binding{{"crop", "input", boxes, "upstream/output"}};
    EXPECT_TRUE(chain.validateInputBindings(binding));
    EXPECT_EQ(chain.getRequiredInputs("infer", binding), binding);
    EXPECT_FALSE(chain.validateInputBindings({binding.front(), binding.front()}));
    EXPECT_FALSE(chain.validateInputBindings({{"crop", "wrong", boxes, "upstream/output"}}));
    EXPECT_FALSE(chain.validateInputBindings(
        {{"crop", "input", outputCapability<ClassificationsT>().payloadType, "upstream/output"}}));
    source.clear();
    ASSERT_TRUE(consumer->configure(source));
    EXPECT_TRUE(chain.membersSupportingDetectionFilter().empty());
}

TEST(OutputCapabilities, MissingForwardAndIncompatibleLocalConnectionsFail) {
    for (const std::string parser : {"RetinaFaceParser", "ImageNetClassificationParser"}) {
        for (const bool first : {false, true}) {
            opk::op::OpRef producer, consumer;
            ASSERT_TRUE(producer.bind(OPK_STDOPS_PATH, "GenericPostprocess"));
            ASSERT_TRUE(consumer.bind(OPK_STDOPS_PATH, "InferenceController"));
            producer->instanceId = "source";
            consumer->instanceId = "crop";
            opk::AttributeMap output, input;
            ASSERT_TRUE(producer->configure(output.set("parser", parser)));
            ASSERT_TRUE(consumer->configure(input.set("sourceOp", "source")));
            opk::op::OpChain chain;
            chain.add(first ? producer : consumer);
            chain.add(first ? consumer : producer);
            EXPECT_EQ(bool(chain.bind()), first && parser == "RetinaFaceParser");
        }
    }
    opk::op::OpRef consumer;
    ASSERT_TRUE(consumer.bind(OPK_STDOPS_PATH, "InferenceController"));
    opk::AttributeMap input;
    EXPECT_FALSE(consumer->configure(input.set("contentType", "humanFace")));
    input.clear();
    ASSERT_TRUE(consumer->configure(input.set("sourceOp", "missing")));
    opk::op::OpChain chain;
    chain.add(consumer);
    EXPECT_FALSE(chain.bind());
}

TEST(OutputCapabilities,
     InvalidationUsesTypedExternalAndLocalEdgesWithoutResettingIndependentStages) {
    opk::op::OpChain chain;
    for (const auto &[id, source, parser] :
         std::array{std::tuple{"first", "upstream/boxes", "YoloParser"},
                    std::tuple{"derived", "first", "ObjectEmbeddingParser"},
                    std::tuple{"independent", "other/boxes", "YoloParser"}}) {
        opk::op::OpRef controller, inference, output;
        ASSERT_TRUE(controller.bind(OPK_STDOPS_PATH, "InferenceController"));
        ASSERT_TRUE(inference.bind(OPK_DELAY_PATH, "Inference"));
        const opk::AttributeMap empty;
        ASSERT_TRUE(inference->configure(empty));
        ASSERT_TRUE(output.bind(OPK_STDOPS_PATH, "GenericPostprocess"));
        controller->libName = "opk-std-ops";
        controller->opName = "InferenceController";
        controller->instanceId = std::string(id) + "-crop";
        output->instanceId = id;
        opk::AttributeMap input, attributes;
        ASSERT_TRUE(controller->configure(
            input.set(std::string_view(id) == "derived" ? "sourceOp" : "sourceProducer", source)));
        ASSERT_TRUE(output->configure(attributes.set("parser", parser)));
        chain.add(controller, opk::op::StageRole::Controller);
        chain.add(inference); // A controller alone does not replace output tensors.
        chain.add(output);
    }
    ASSERT_TRUE(chain.bind());
    const auto boxes = outputCapability<BoxDetectionsT>().payloadType;
    const auto embeddings = outputCapability<ObjectEmbeddingsT>().payloadType;
    const auto filtered = outputCapability<FilteredDetectionsT>().payloadType;
    // The standard controller reads metadata, not preceding inference tensors.
    const std::vector<opk::OutputReference> expected{{boxes, "upstream/boxes"},
                                                     {filtered, "infer/first-crop"},
                                                     {boxes, "infer/first"},
                                                     {filtered, "infer/derived-crop"},
                                                     {embeddings, "infer/derived"}};
    EXPECT_EQ(chain.invalidateImageState({{boxes, "upstream/boxes"}}, "infer", {}), expected);
    EXPECT_EQ(chain.invalidateImageState({{embeddings, "upstream/boxes"}}, "infer", {}).size(), 1U);
    EXPECT_EQ(
        chain.invalidateImageState(
            {}, "infer", {}, opk::op::ImageInvalidationScope::DependenciesOnly, {"first-crop"}),
        (std::vector<opk::OutputReference>{{filtered, "infer/first-crop"},
                                           {boxes, "infer/first"},
                                           {filtered, "infer/derived-crop"},
                                           {embeddings, "infer/derived"}}));
    const std::vector<opk::InputBinding> bindings{{"first-crop", "input", boxes, "rebound/boxes"}};
    EXPECT_EQ(chain.invalidateImageState({{boxes, "upstream/boxes"}}, "infer", bindings).size(),
              1U);
    EXPECT_EQ(chain.invalidateImageState({{boxes, "rebound/boxes"}}, "infer", bindings).size(), 5U);
    EXPECT_EQ(
        chain.invalidateImageState({}, "infer", bindings, opk::op::ImageInvalidationScope::LocalRoi)
            .size(),
        6U);
    const opk::OutputReference filter{filtered, "middle/filter"};
    const auto fromFilter =
        chain.invalidateImageState({filter},
                                   "infer",
                                   {},
                                   opk::op::ImageInvalidationScope::DependenciesOnly,
                                   {},
                                   {{filter.producerId, {{boxes, "upstream/boxes"}}}});
    EXPECT_NE(std::ranges::find(fromFilter, opk::OutputReference{boxes, "infer/first"}),
              fromFilter.end());
    EXPECT_EQ(std::ranges::find(fromFilter, opk::OutputReference{boxes, "infer/independent"}),
              fromFilter.end());
    const opk::FilterSourceMap rebind{{filter.producerId, {{boxes, "other/boxes"}}}};
    chain.invalidateImageState(
        {filter}, "infer", {}, opk::op::ImageInvalidationScope::DependenciesOnly, {}, rebind);
    const auto afterRebind = chain.invalidateImageState(
        {filter}, "infer", {}, opk::op::ImageInvalidationScope::DependenciesOnly, {}, rebind);
    EXPECT_EQ(std::ranges::find(afterRebind, opk::OutputReference{boxes, "infer/first"}),
              afterRebind.end());
    EXPECT_NE(std::ranges::find(afterRebind, opk::OutputReference{boxes, "infer/independent"}),
              afterRebind.end());
}
TEST(OutputCapabilities, NonFilteringChainsIgnoreFilterHistoryButKeepExplicitTypedDependencies) {
    opk::op::OpRef observer;
    ASSERT_TRUE(observer.bind(OPK_DELAY_PATH, "Delay"));
    observer->instanceId = "observer";
    const auto filtered = outputCapability<FilteredDetectionsT>().payloadType;
    const auto boxes = outputCapability<BoxDetectionsT>().payloadType;
    opk::AttributeMap attributes;
    attributes.set("required-payload-type", filtered)
        .set("required-producer", "selected/filter")
        .set("provided-payload-type", boxes)
        .set("expect-invalidated", false);
    ASSERT_TRUE(observer->configure(attributes));
    auto *const operation = observer.get();
    opk::op::OpChain chain;
    chain.add(observer);
    ASSERT_TRUE(chain.bind());
    open_perception_kit::FrameResults results;
    opk::op::OpChainContext context;
    context.frameResults = &results;
    ASSERT_TRUE(chain.execute(context));
    for (size_t index = 0; index <= opk::MaxInvalidationAddresses; ++index) {
        const auto id = "unrelated/filter-" + std::to_string(index);
        FilteredDetectionsT record;
        const auto producer = open_perception_kit::makeProducerInfo(id, "fixture", "");
        record.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
        record.source_payload_type = boxes;
        record.source_producer = "unrelated/boxes";
        open_perception_kit::FrameResults frame;
        frame.add(std::move(record));
        EXPECT_TRUE(chain.observeInputFilters(frame, "infer", {}).empty());
        const std::vector<opk::OutputReference> event{{filtered, id}};
        EXPECT_EQ(chain.invalidateImageState(event, "infer", {}), event);
    }
    ASSERT_TRUE(chain.execute(
        context)); // Observations/unrelated events did not notify the explicit reader.
    const auto affected = chain.invalidateImageState({{filtered, "selected/filter"}}, "infer", {});
    EXPECT_NE(std::ranges::find(affected, opk::OutputReference{boxes, "infer/observer"}),
              affected.end());
    ASSERT_TRUE(operation->configure(attributes.set("expect-invalidated", true)));
    ASSERT_TRUE(chain.execute(context));
    ASSERT_TRUE(operation->configure(attributes.set("expect-invalidated", false)));
    EXPECT_TRUE(chain.observeInputFilters(results, "infer", {}).empty());
    ASSERT_TRUE(chain.execute(context));
}

TEST(OutputCapabilities, FilteringChainsRetainDependencyLimitsAndRebindTheirCapability) {
    opk::op::OpRef controller;
    ASSERT_TRUE(controller.bind(OPK_STDOPS_PATH, "InferenceController"));
    controller->instanceId = "crop";
    opk::AttributeMap attributes;
    ASSERT_TRUE(controller->configure(attributes.set("sourceProducer", "detector")));
    auto *const operation = controller.get();
    opk::op::OpChain chain;
    chain.add(controller);
    ASSERT_TRUE(chain.bind());
    const auto filtered = outputCapability<FilteredDetectionsT>().payloadType;
    const auto boxes = outputCapability<BoxDetectionsT>().payloadType;
    const opk::OutputReference event{filtered, "filter-0"};
    const auto affected =
        chain.invalidateImageState({event},
                                   "infer",
                                   {},
                                   opk::op::ImageInvalidationScope::DependenciesOnly,
                                   {},
                                   {{event.producerId, {{boxes, "detector"}}}});
    EXPECT_NE(std::ranges::find(affected, opk::OutputReference{filtered, "infer/crop"}),
              affected.end());
    const auto observe = [&](const size_t index) {
        FilteredDetectionsT record;
        const auto producer =
            open_perception_kit::makeProducerInfo("filter-" + std::to_string(index), "fixture", "");
        record.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
        record.source_payload_type = boxes;
        record.source_producer = "detector";
        open_perception_kit::FrameResults frame;
        frame.add(std::move(record));
        EXPECT_TRUE(chain.observeInputFilters(frame, "infer", {}).empty());
    };
    for (size_t index = 0; index < opk::MaxInvalidationAddresses; ++index)
        observe(index);
    EXPECT_THROW(observe(opk::MaxInvalidationAddresses), std::length_error);
    EXPECT_THROW(chain.invalidateImageState({{filtered, "overflow"}}, "infer", {}),
                 std::length_error);
    attributes.clear();
    ASSERT_TRUE(operation->configure(attributes));
    ASSERT_TRUE(chain.bind());
    for (size_t index = 0; index <= opk::MaxInvalidationAddresses; ++index)
        observe(index);
}
} // namespace
