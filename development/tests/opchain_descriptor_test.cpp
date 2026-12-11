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

#include <array>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>

#include "op/OpChain.h"
#include "op/OpChainDescriptor.h"

namespace {

nlohmann::json descriptor(std::string modelDescriptor,
                          std::string id = "opk-future-ops/inference/Inference") {
    return {
        {"version", "3.0.0"},
        {"name", "test"},
        {"description", "Path resolution test."},
        {"ops",
         {{{"id", std::move(id)},
           {"attributes", {{"modelDescriptor", std::move(modelDescriptor)}}}}}},
    };
}

} // namespace

TEST(OpChainDescriptor, ResolvesModelDescriptorRelativeToSource) {
    const auto directory = std::filesystem::path("opk_opchain_descriptor_test") / "opchains";
    std::filesystem::remove_all(directory.parent_path());
    std::filesystem::create_directories(directory);
    const auto targetDirectory = directory.parent_path() / "model-target";
    std::filesystem::create_directories(targetDirectory / "child");
    std::filesystem::create_directory_symlink(std::filesystem::absolute(targetDirectory / "child"),
                                              directory / "linked");
    std::ofstream(targetDirectory / "model.json") << "target";
    std::ofstream(directory / "model.json") << "lexically-normalized";
    const auto descriptorPath = directory / "opchain.json";
    std::ofstream(descriptorPath) << descriptor("linked/../model.json");

    const auto result = opk::op::OpChainDescriptor::fromFile(descriptorPath.string());

    ASSERT_TRUE(result.has_value());
    const auto resolved = result->ops[0].attributes.getString("modelDescriptor");
    EXPECT_EQ(resolved, (std::filesystem::absolute(directory) / "linked/../model.json").string());
    std::string marker;
    std::ifstream(resolved) >> marker;
    EXPECT_EQ(marker, "target");
    std::filesystem::remove_all(directory.parent_path());
}

TEST(OpChainDescriptor, PreservesUnsignedFilterParameterIds) {
    const auto maxId = std::numeric_limits<std::uint64_t>::max();
    const nlohmann::json parameters = {{"ids", {maxId}}};
    const auto attributes = parameters.get<opk::AttributeMap>();
    EXPECT_EQ(nlohmann::json(attributes).dump(), parameters.dump());
}

TEST(OpChainDescriptor, DefaultInstanceIdsUseStablePerOpOccurrences) {
    EXPECT_EQ(opk::op::makeDefaultInstanceId("opk-python-ops/PythonScript", 0),
              "opk-python-ops-PythonScript-0");
    EXPECT_EQ(opk::op::makeDefaultInstanceId("opk-python-ops/PythonScript", 1),
              "opk-python-ops-PythonScript-1");
    EXPECT_EQ(opk::op::makeDefaultInstanceId("other/Operation", 0), "other-Operation-0");
    EXPECT_EQ(opk::op::makeDefaultInstanceId(".custom/Operation", 0), "op-.custom-Operation-0");
    EXPECT_EQ(opk::op::makeDefaultInstanceId("\xc3\xa9/Operation", 0), "op----Operation-0");
}

TEST(OpChainDescriptor, ResolvesCustomOpModelDescriptorAttributes) {
    const auto directory = std::filesystem::path("opk_opchain_descriptor_test") / "custom";
    std::filesystem::remove_all(directory.parent_path());
    std::filesystem::create_directories(directory);
    const auto descriptorPath = directory / "opchain.json";
    std::ofstream(descriptorPath) << descriptor("model.json",
                                                "custom/intermediate-process/InferenceLike");

    const auto result = opk::op::OpChainDescriptor::fromFile(descriptorPath.string());

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->ops[0].attributes.getString("modelDescriptor"),
              (std::filesystem::absolute(directory) / "model.json").string());

    const auto absolute = std::filesystem::absolute("encoder/model.json").string();
    std::ofstream(descriptorPath) << descriptor(absolute,
                                                "custom/intermediate-process/PromptPrepare");
    const auto absoluteResult = opk::op::OpChainDescriptor::fromFile(descriptorPath.string());
    ASSERT_TRUE(absoluteResult.has_value());
    EXPECT_EQ(absoluteResult->ops[0].attributes.getString("modelDescriptor"), absolute);

    for (const nlohmann::json &invalidPath :
         nlohmann::json::array({7, "https://example/model.json", "model\tname.json"})) {
        auto invalid = descriptor("model.json", "custom/intermediate-process/PromptPrepare");
        invalid["ops"][0]["attributes"]["modelDescriptor"] = invalidPath;
        std::ofstream(descriptorPath) << invalid;
        EXPECT_FALSE(opk::op::OpChainDescriptor::fromFile(descriptorPath.string())) << invalidPath;
    }
    std::filesystem::remove_all(directory.parent_path());
}

TEST(OpChainDescriptor, ResolvesOnlyFileAttributesDeclaredByTheOperation) {
    struct CustomOp final : opk::op::Op, opk::op::OpInterfaceDescriptorFiles {
        std::span<const std::string_view> descriptorFileAttributes() const override {
            static constexpr std::array<std::string_view, 3> files{
                "script", "vocabulary", "modelDescriptor"};
            return files;
        }

        opk::Result<void> configure(const opk::AttributeMap &attributes) override {
            configured = attributes;
            return {};
        }

        opk::Result<void> bind(size_t, const std::vector<opk::op::Op *> &) override {
            return {};
        }

        opk::Result<opk::op::OpSignal> process(opk::op::OpChainContext &) override {
            return opk::op::OpSignal::Continue;
        }

        opk::AttributeMap configured;
    } operation;

    const auto directory = std::filesystem::path("opk_opchain_descriptor_test") / "custom-files";
    std::filesystem::create_directories(directory);
    const auto file = directory / "opchain.json";
    const auto absolute = std::filesystem::absolute("vocabulary.gz").string();
    auto chain = descriptor("unused", "vendor/intermediate-process/CustomOp");
    chain["ops"][0]["attributes"] = {{"modelDescriptor", "backend.json"},
                                     {"script", "scripts/tokenizer.py"},
                                     {"vocabulary", absolute},
                                     {"label", "leave/as-is"}};
    std::ofstream(file) << chain;
    const auto parsed = opk::op::OpChainDescriptor::fromFile(file.string());
    ASSERT_TRUE(parsed);
    const auto &attributes = parsed->ops.front().attributes;
    ASSERT_TRUE(operation.configureFromDescriptor(attributes, parsed->directory));
    EXPECT_EQ(operation.configured.getString("script"),
              (std::filesystem::absolute(directory) / "scripts/tokenizer.py").string());
    EXPECT_EQ(operation.configured.getString("vocabulary"), absolute);
    EXPECT_EQ(operation.configured.getString("modelDescriptor"),
              (std::filesystem::absolute(directory) / "backend.json").string());
    EXPECT_EQ(operation.configured.getString("label"), "leave/as-is");
    EXPECT_EQ(attributes.getString("script"), "scripts/tokenizer.py");

    auto invalid = attributes;
    invalid.set("script", std::int64_t{7});
    const auto rejected = operation.configureFromDescriptor(invalid, parsed->directory);
    ASSERT_FALSE(rejected);
    EXPECT_EQ(rejected.error().flag, opk::ErrorFlag::InvalidData);
    std::filesystem::remove_all(directory);
}

TEST(OpChainDescriptor, PreservesCanonicalJsonAndAbsolutePaths) {
    const auto absolute = std::filesystem::absolute("models/example/model.json").string();
    const auto relative = opk::op::OpChainDescriptor::fromJson(descriptor("model.json").dump());
    const auto absoluteResult = opk::op::OpChainDescriptor::fromJson(descriptor(absolute).dump());

    const auto directory = std::filesystem::path("opk_opchain_descriptor_test") / "absolute";
    std::filesystem::remove_all(directory.parent_path());
    std::filesystem::create_directories(directory);
    const auto descriptorPath = directory / "opchain.json";
    std::ofstream(descriptorPath) << descriptor(absolute);
    const auto fileBacked = opk::op::OpChainDescriptor::fromFile(descriptorPath.string());

    ASSERT_TRUE(relative.has_value());
    EXPECT_EQ(relative->ops[0].attributes.getString("modelDescriptor"), "model.json");
    EXPECT_EQ(nlohmann::json(*relative), descriptor("model.json"));
    ASSERT_TRUE(absoluteResult.has_value());
    EXPECT_EQ(absoluteResult->ops[0].attributes.getString("modelDescriptor"), absolute);
    ASSERT_TRUE(fileBacked.has_value());
    EXPECT_EQ(fileBacked->ops[0].attributes.getString("modelDescriptor"), absolute);
    std::filesystem::remove_all(directory.parent_path());

    auto executionDocument = descriptor("model.json");
    executionDocument["version"] = "3.0.0";
    const auto omitted{opk::op::OpChainDescriptor::fromJson(executionDocument.dump())};
    ASSERT_TRUE(omitted);
    EXPECT_FALSE(omitted->execution);
    EXPECT_EQ(nlohmann::json(*omitted), executionDocument);

    executionDocument["execution"] = {{"preprocessing", "gpu"}};
    const auto configured{opk::op::OpChainDescriptor::fromJson(executionDocument.dump())};
    ASSERT_TRUE(configured);
    ASSERT_TRUE(configured->execution);
    EXPECT_EQ(configured->execution->preprocessing, opk::op::ExecutionMode::Gpu);
    EXPECT_EQ(nlohmann::json(*configured), executionDocument);

    executionDocument["execution"] = nlohmann::json::object();
    const auto empty{opk::op::OpChainDescriptor::fromJson(executionDocument.dump())};
    ASSERT_TRUE(empty);
    ASSERT_TRUE(empty->execution);
    EXPECT_FALSE(empty->execution->preprocessing);
    EXPECT_EQ(nlohmann::json(*empty), executionDocument);
}

TEST(OpChainDescriptor, RejectsUriModelDescriptor) {
    const auto result =
        opk::op::OpChainDescriptor::fromJson(descriptor("https://example.com/model.json").dump());

    ASSERT_FALSE(result.has_value());
    EXPECT_NE(result.error().info.find("schema.validation"), std::string::npos);
}

TEST(OpChainDescriptor, ResolvesPythonScriptPathsRelativeToModelDescriptor) {
    const auto root = std::filesystem::path("opk_opchain_descriptor_test") / "python";
    const auto opchainDirectory = root / "opchains";
    const auto modelDirectory = root / "models" / "example";
    std::filesystem::remove_all(root.parent_path());
    std::filesystem::create_directories(opchainDirectory);
    std::filesystem::create_directories(modelDirectory);
    const auto descriptorPath = opchainDirectory / "opchain.json";
    nlohmann::json value = {
        {"version", "3.0.0"},
        {"name", "python"},
        {"description", "Python path resolution test."},
        {"ops",
         {{{"id", "opk-future-ops/inference/Inference"},
           {"attributes", {{"modelDescriptor", "../models/example/model.json"}}}},
          {{"id", "opk-python-ops/postprocess/PythonScript"},
           {"attributes",
            {{"script", "scripts/process.py"},
             {"pythonPaths", {"modules", std::filesystem::absolute("shared").string()}}}}}}},
    };
    value["ops"].push_back({{"id", "custom/intermediate-process/PromptPrepare"},
                            {"attributes", {{"modelDescriptor", "../encoders/model.json"}}}});
    std::ofstream(descriptorPath) << value;

    const auto result = opk::op::OpChainDescriptor::fromFile(descriptorPath.string());

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->ops[1].attributes.getString("script"),
              (std::filesystem::absolute(opchainDirectory) / "../models/example/scripts/process.py")
                  .string());
    const auto &paths = result->ops[1].attributes.getArray("pythonPaths");
    ASSERT_EQ(paths.size(), 2U);
    EXPECT_EQ(paths[0].asString(),
              (std::filesystem::absolute(opchainDirectory) / "../models/example/modules").string());
    EXPECT_EQ(paths[1].asString(), std::filesystem::absolute("shared").string());
    std::filesystem::remove_all(root.parent_path());
}

TEST(OpChainDescriptor, RejectsRelativePythonScriptPathsWithoutModelDescriptor) {
    const auto directory = std::filesystem::path("opk_opchain_descriptor_test") / "python-no-model";
    std::filesystem::remove_all(directory.parent_path());
    std::filesystem::create_directories(directory);
    const auto descriptorPath = directory / "opchain.json";
    nlohmann::json value = {
        {"version", "3.0.0"},
        {"name", "python"},
        {"description", "Python path resolution test."},
        {"ops",
         {{{"id", "opk-python-ops/postprocess/PythonScript"},
           {"attributes", {{"script", "scripts/process.py"}}}}}},
    };
    std::ofstream(descriptorPath) << value;

    const auto result = opk::op::OpChainDescriptor::fromFile(descriptorPath.string());

    ASSERT_FALSE(result.has_value());
    EXPECT_NE(result.error().info.find("require an inference modelDescriptor"), std::string::npos);
    std::filesystem::remove_all(directory.parent_path());
}

TEST(OpChainDescriptor, RejectsAmbiguousRelativePythonScriptPaths) {
    const auto directory =
        std::filesystem::path("opk_opchain_descriptor_test") / "python-ambiguous";
    std::filesystem::remove_all(directory.parent_path());
    std::filesystem::create_directories(directory);
    const auto descriptorPath = directory / "opchain.json";
    nlohmann::json value = {
        {"version", "3.0.0"},
        {"name", "python"},
        {"description", "Python path resolution test."},
        {"ops",
         {{{"id", "opk-future-ops/inference/Inference"},
           {"attributes", {{"modelDescriptor", "models/first/model.json"}}}},
          {{"id", "opk-future-ops/inference/Inference"},
           {"attributes", {{"modelDescriptor", "models/second/model.json"}}}},
          {{"id", "opk-python-ops/postprocess/PythonScript"},
           {"attributes", {{"script", "scripts/process.py"}}}}}},
    };
    std::ofstream(descriptorPath) << value;

    const auto result = opk::op::OpChainDescriptor::fromFile(descriptorPath.string());

    ASSERT_FALSE(result.has_value());
    EXPECT_NE(result.error().info.find("ambiguous"), std::string::npos);
    std::filesystem::remove_all(directory.parent_path());
}

TEST(OpChainDescriptor, AllowsAbsolutePythonScriptPathsWithMultipleModelDirectories) {
    const auto directory = std::filesystem::path("opk_opchain_descriptor_test") / "python-absolute";
    std::filesystem::remove_all(directory.parent_path());
    std::filesystem::create_directories(directory);
    const auto descriptorPath = directory / "opchain.json";
    const auto absoluteScript = std::filesystem::absolute("scripts/process.py").string();
    const auto absolutePythonPath = std::filesystem::absolute("modules").string();
    nlohmann::json value = {
        {"version", "3.0.0"},
        {"name", "python"},
        {"description", "Python path resolution test."},
        {"ops",
         {{{"id", "opk-future-ops/inference/Inference"},
           {"attributes", {{"modelDescriptor", "models/first/model.json"}}}},
          {{"id", "opk-future-ops/inference/Inference"},
           {"attributes", {{"modelDescriptor", "models/second/model.json"}}}},
          {{"id", "opk-python-ops/postprocess/PythonScript"},
           {"attributes", {{"script", absoluteScript}, {"pythonPaths", {absolutePythonPath}}}}}}},
    };
    std::ofstream(descriptorPath) << value;

    const auto result = opk::op::OpChainDescriptor::fromFile(descriptorPath.string());

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->ops[2].attributes.getString("script"), absoluteScript);
    const auto &paths = result->ops[2].attributes.getArray("pythonPaths");
    ASSERT_EQ(paths.size(), 1U);
    EXPECT_EQ(paths[0].asString(), absolutePythonPath);
    std::filesystem::remove_all(directory.parent_path());
}

TEST(OpChainDescriptor, SetupRejectsInvalidSemanticsBeforePluginBinding) {
    opk::op::OpChainDescriptor invalid{
        .name = "invalid loop",
        .description = "Must fail before plugin lookup.",
        .displayName = {},
        .task = {},
        .runtime = {},
        .ops = {{.id = "missing/CustomOp", .loopId = 1, .attributes = {}}},
        .version = {},
    };
    opk::op::OpChain chain;

    const auto result = chain.setupFromDescriptor(invalid);

    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().flag, opk::ErrorFlag::InvalidOpChain);
    EXPECT_NE(result.error().info.find("opchain.v3.loop-group"), std::string::npos);
}

TEST(OpChainDescriptor, RejectsNonIntegerTurnDetectorAttributesBeforeStartup) {
    for (const auto &[attribute, number] : {std::pair{"hopSampleCount", "512"},
                                            std::pair{"inputWindowSampleCount", "8000"},
                                            std::pair{"silenceMs", "700"},
                                            std::pair{"retryMs", "500"},
                                            std::pair{"maxAttempts", "3"}}) {
        const std::string prefix =
            R"({"version":"3.0.0","name":"turn-notation","description":"Validate turn notation.",
                "ops":[{"id":"opk-std-ops/audio-preprocess/TurnDetector","attributes":{")" +
            std::string(attribute) + "\":";
        ASSERT_TRUE(opk::op::OpChainDescriptor::fromJson(prefix + number + "}}]}"));

        for (const auto *const suffix : {".0", "e0"}) {
            const std::string json = prefix + number + suffix + "}}]}";
            SCOPED_TRACE(json);
            EXPECT_NO_THROW({
                const auto parsed = opk::op::OpChainDescriptor::fromJson(json);
                EXPECT_FALSE(parsed);
                if (!parsed) {
                    EXPECT_NE(parsed.error().info.find("opchain.v3.turn-detector-integer"),
                              std::string::npos);
                    EXPECT_NE(
                        parsed.error().info.find(std::string("/ops/0/attributes/") + attribute),
                        std::string::npos);
                }

                // Programmatically constructed descriptors also pass through startup validation.
                const auto unchecked =
                    nlohmann::json::parse(json).get<opk::op::OpChainDescriptor>();
                opk::op::OpChain chain;
                const auto setup = chain.setupFromDescriptor(unchecked);
                EXPECT_FALSE(setup);
                if (!setup) {
                    EXPECT_EQ(setup.error().flag, opk::ErrorFlag::InvalidOpChain);
                    EXPECT_NE(setup.error().info.find("opchain.v3.turn-detector-integer"),
                              std::string::npos);
                }
            });
        }
    }
}

TEST(OpChainDescriptor, ValidatesConfigurableAudioFrontendBeforeStartup) {
    auto value = descriptor("model.json");
    const nlohmann::json frontend = {
        {"windowSampleCount", 384},
        {"fftSize", 384},
        {"windowLengthSamples", 300},
        {"frameHopSamples", 128},
        {"minFrequencyHz", 50},
        {"maxFrequencyHz", 7800},
        {"logOffset", 1e-7},
        {"layout", "mel-major"},
        {"normalization", {{"kind", "rolling"}, {"epsilon", 1e-6}, {"historyFrames", 7}}}};
    value["ops"] = {{{"id", "opk-std-ops/audio-preprocess/GenericAudioPreprocess"},
                     {"attributes", {{"logMel", frontend}}}}};
    EXPECT_TRUE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    value["ops"][0]["attributes"]["contextSampleCount"] = 0;
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    value["ops"][0]["attributes"].erase("contextSampleCount");
    auto &normalization = value["ops"][0]["attributes"]["logMel"]["normalization"];
    normalization["historyFrames"] = 0;
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    normalization = {{"kind", "none"}};
    EXPECT_TRUE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    normalization["epsilon"] = 1e-8;
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
}

TEST(OpChainDescriptor, ValidatesVoiceActivityIntegerNotationBeforeStartup) {
    auto value = descriptor("model.json");
    value["ops"] = {{{"id", "opk-std-ops/postprocess/GenericPostprocess"},
                     {"attributes",
                      {{"parser", "VoiceActivityParser"},
                       {"outputTensorIndex", 1},
                       {"scoreIndex", 2},
                       {"activation", "none"},
                       {"thresholdOn", 0.7},
                       {"thresholdOff", 0.3},
                       {"attackMs", 30},
                       {"releaseMs", 60}}}}};
    ASSERT_TRUE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    for (const auto *const attribute :
         {"outputTensorIndex", "scoreIndex", "attackMs", "releaseMs"}) {
        value["ops"][0]["attributes"][attribute] = 0.0;
        const auto rejected = opk::op::OpChainDescriptor::fromJson(value.dump());
        ASSERT_FALSE(rejected);
        EXPECT_NE(rejected.error().info.find("opchain.v3.audio-parser-integer"), std::string::npos);
        value["ops"][0]["attributes"][attribute] = 0;
        EXPECT_TRUE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    }
}

TEST(OpChainDescriptor, ValidatesKeywordLabelsAndExplicitDecoding) {
    auto value = descriptor("model.json");
    value["ops"] = {{{"id", "opk-std-ops/postprocess/GenericPostprocess"},
                     {"attributes",
                      {{"parser", "KeywordClassificationParser"},
                       {"labelSet", "test:commands-v1"},
                       {"outputTensorIndex", 1},
                       {"activation", "none"},
                       {"confidenceThreshold", 0.65},
                       {"labels", {"open", nullptr, "close"}}}}}};
    ASSERT_TRUE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    auto &attributes = value["ops"][0]["attributes"];
    attributes["labels"] = {nullptr, nullptr};
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    attributes["labels"] = {"open", ""};
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    attributes["labels"] = {"open", "close"};
    attributes.erase("confidenceThreshold");
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
}

TEST(OpChainDescriptor, ExplicitRolesRoundTripAndRejectUnknownValues) {
    for (const auto *const role :
         {"image-preprocess", "input-preprocess", "postprocess", "intermediate-process"}) {
        auto value = descriptor("model.json", "custom/intermediate-process/Operation");
        value["version"] = "3.0.0";
        value["ops"][0]["id"] = std::format("custom/{}/Operation", role);
        value["ops"].push_back(
            {{"id", "custom/intermediate-process/Next"}, {"attributes", nlohmann::json::object()}});
        const auto parsed = opk::op::OpChainDescriptor::fromJson(value.dump());
        ASSERT_TRUE(parsed);
        EXPECT_EQ(nlohmann::json(*parsed), value);
    }
    auto value = descriptor("model.json", "custom/intermediate-process/Operation");
    value["ops"][0]["id"] = "custom/unknown/Operation";
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
}

TEST(OpChainDescriptor, MissingRolesAndPreviousMajorAreRejected) {
    auto value = descriptor("model.json");
    value["ops"][0]["id"] = "opk-future-ops/Inference";
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    EXPECT_THROW(value["ops"][0].get<opk::op::OpChainDescriptor::Op>(), std::invalid_argument);
    value = descriptor("model.json");
    value["version"] = "2.1.0";
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    for (const auto *const role : {"inference", "audio-preprocess"}) {
        value = descriptor("model.json", "custom/intermediate-process/Backend");
        value["ops"][0]["id"] = std::format("custom/{}/Operation", role);
        const auto parsed = opk::op::OpChainDescriptor::fromJson(value.dump());
        ASSERT_TRUE(parsed);
        EXPECT_EQ(nlohmann::json(*parsed), value);
    }
}

TEST(OpChainDescriptor, SelectedUsePreservesFactoryAndImplicitInstanceIdentity) {
    const auto script = [](const std::string &id) {
        return nlohmann::json{{"id", id}, {"attributes", {{"script", "example.py"}}}};
    };
    auto value = descriptor("model.json");
    value["ops"] = {script("opk-python-ops/intermediate-process/PythonScript"),
                    script("opk-python-ops/postprocess/PythonScript")};
    const auto parsed = opk::op::OpChainDescriptor::fromJson(value.dump());
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->ops[0].id, "opk-python-ops/PythonScript");
    EXPECT_EQ(parsed->ops[1].id, parsed->ops[0].id);
    EXPECT_NE(parsed->ops[0].role, parsed->ops[1].role);
    EXPECT_EQ(nlohmann::json(*parsed), value);

    // The second script still owns occurrence 1 when its selected use changes.
    value["ops"].push_back(script("opk-python-ops/postprocess/PythonScript"));
    value["ops"].back()["instanceId"] = "opk-python-ops-PythonScript-1";
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
}

TEST(OpChainDescriptor, RejectsLegacyRoleAndMalformedOrContradictoryIds) {
    auto value = descriptor("model.json");
    value["ops"][0]["role"] = "inference";
    EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump()));
    value["ops"][0].erase("role");
    for (const auto *const id : {"/inference/Run",
                                 "vendor//Run",
                                 "vendor/inference/",
                                 "vendor/inference/group/Run",
                                 "opk-onnx-ops/postprocess/Inference",
                                 "opk-std-ops/controller/GenericPostprocess"}) {
        value["ops"][0]["id"] = id;
        EXPECT_FALSE(opk::op::OpChainDescriptor::fromJson(value.dump())) << id;
    }
}
