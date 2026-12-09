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

#include "RepositoryValidatorInternal.h"
#include "ValidatorInternal.h"
#include "config_validator_test_support.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace {

using opk::config::test::hasRule;
using opk::config::test::TemporaryRepository;

TEST(ConfigValidator, RepositoryAllowsSharedNamesForBackendVariants) {
    TemporaryRepository repository;
    repository.writeModel("first", "Shared name");
    repository.writeModel("second", "Shared name");

    const auto report = opk::config::detail::validateRepository(repository.root());

    EXPECT_TRUE(report.ok()) << report.toText();
}

TEST(ConfigValidator, RepositoryMetaValidatesLiveSchemaBundle) {
    TemporaryRepository repository;
    const auto schemaPath = repository.root() / "config/schemas/v2/model.schema.json";
    std::ifstream input(schemaPath);
    auto schema = nlohmann::json::parse(input);
    schema["$id"] = "urn:wrong:model";
    std::ofstream(schemaPath) << schema;

    const auto report = opk::config::detail::validateRepository(repository.root());

    EXPECT_TRUE(hasRule(report, "schema.id"));
}

TEST(ConfigValidator, RepositoryReportsMissingSchemaAndDescriptorDirectory) {
    TemporaryRepository repository;
    std::filesystem::remove(repository.root() / "config/schemas/v2/model.schema.json");
    auto report = opk::config::detail::validateRepository(repository.root());
    EXPECT_TRUE(hasRule(report, "schema.read"));

    const TemporaryRepository missingDirectoryRepository;
    std::filesystem::remove_all(missingDirectoryRepository.root() / "config/opchains");
    report = opk::config::detail::validateRepository(missingDirectoryRepository.root());
    EXPECT_TRUE(hasRule(report, "repository.discovery"));
}

TEST(ConfigValidator, RepositoryReportsMissingQualifiedIdSchema) {
    const TemporaryRepository repository;
    const auto idSchema = repository.root() / "config/schemas/v3/opchain/id.schema.json";
    ASSERT_TRUE(std::filesystem::remove(idSchema));
    const auto report = opk::config::detail::validateRepository(repository.root());
    EXPECT_TRUE(hasRule(report, "schema.read"));
}

TEST(ConfigValidator, RepositoryRejectsUnknownDescriptorFilename) {
    TemporaryRepository repository;
    std::ofstream(repository.root() / "config/models/first/descriptor.json") << "{}";

    const auto report = opk::config::detail::validateRepository(repository.root());

    EXPECT_TRUE(hasRule(report, "dispatch.filename"));
}

TEST(ConfigValidator, RepositoryExcludesOnlyDeclaredModelArtifacts) {
    TemporaryRepository repository;
    std::ofstream(repository.root() / "config/model-assets.json") << R"({
        "first": {"archive": {"metadata.json": {"member": "upstream/metadata.json"}}},
        "second/vocabulary.json": {"url": "https://example.invalid/vocabulary.json"}
    })";
    std::ofstream(repository.root() / "config/models/first/metadata.json") << "{}";
    std::ofstream(repository.root() / "config/models/second/vocabulary.json") << "[]";
    EXPECT_TRUE(opk::config::detail::validateRepository(repository.root()).ok());
    std::ofstream(repository.root() / "config/models/second/metadata.json") << "{}";
    EXPECT_TRUE(
        hasRule(opk::config::detail::validateRepository(repository.root()), "dispatch.filename"));
}

TEST(ConfigValidator, ArtifactManifestCannotHideDescriptorsOrInvalidPaths) {
    TemporaryRepository repository;
    std::ofstream(repository.root() / "config/model-assets.json") << R"({
        "first": {"archive": {"model.json": {}, "opchain-.json": {}}},
        "../pipelines/invalid.json": {}
    })";
    std::ofstream(repository.root() / "config/models/first/model.json") << "{}";
    std::ofstream(repository.root() / "config/models/first/opchain-.json") << "{}";
    const auto report = opk::config::detail::validateRepository(repository.root());
    EXPECT_TRUE(hasRule(report, "repository.artifacts"));
    EXPECT_TRUE(hasRule(report, "dispatch.version"));
    EXPECT_TRUE(hasRule(report, "dispatch.filename"));
    EXPECT_FALSE(report.ok());
    std::ofstream(repository.root() / "config/model-assets.json") << "{";
    EXPECT_FALSE(opk::config::detail::validateRepository(repository.root()).ok());
}

TEST(ConfigValidator, RepositoryRejectsEmptyOpChainVariant) {
    TemporaryRepository repository;
    std::ofstream(repository.root() / "config/opchains/opchain-.json") << "{}";

    const auto report = opk::config::detail::validateRepository(repository.root());

    EXPECT_TRUE(hasRule(report, "dispatch.filename"));
    EXPECT_FALSE(hasRule(report, "dispatch.version"));
}

TEST(ConfigValidator, RepositoryValidatesNestedPipelinesByDirectory) {
    TemporaryRepository repository;
    const auto directory = repository.root() / "config/pipelines/testing";
    std::filesystem::create_directory(directory);
    const auto path = directory / "model.json";
    std::ofstream(path) << R"({"version":"2.0.0","description":"future","pipeline":"fakesrc"})";
    const auto unsupported = opk::config::detail::validateRepository(repository.root());
    ASSERT_EQ(unsupported.issues.size(), 1U);
    EXPECT_TRUE(hasRule(unsupported, "dispatch.unsupported"));
    EXPECT_EQ(unsupported.issues.front().file, "config/pipelines/testing/model.json");
    std::ofstream(path) << R"({"version":"1.0.0","description":"valid","pipeline":"fakesrc"})";
    EXPECT_TRUE(opk::config::detail::validateRepository(repository.root()).ok());
}

TEST(ConfigValidator, RepositoryRejectsEmptyModelVariant) {
    TemporaryRepository repository;
    std::ofstream(repository.root() / "config/models/first/model-.json") << "{}";

    const auto report = opk::config::detail::validateRepository(repository.root());

    EXPECT_TRUE(hasRule(report, "dispatch.filename"));
    EXPECT_FALSE(hasRule(report, "dispatch.version"));
}

TEST(ConfigValidator, RepositoryLoadsMobileGazeWithStaticOutputs) {
    const auto path = std::filesystem::path(OPK_REPOSITORY_ROOT) /
                      "config/models/mobilegaze-mobilenet-v2/model.json";
    std::ifstream input(path);
    std::ostringstream content;
    content << input.rdbuf();

    const auto descriptor = opk::config::validateModelJson(content.str(), path.string());

    ASSERT_TRUE(descriptor) << (descriptor ? "" : descriptor.error().toText());
    ASSERT_EQ(descriptor->inputTensors.size(), 1U);
    EXPECT_EQ(descriptor->inputTensors.front().shape, opk::Shape(1, 3, 448, 448));
    ASSERT_EQ(descriptor->outputTensors.size(), 2U);
    EXPECT_EQ(descriptor->outputTensors.front().shape, opk::Shape(1, 90));
}

TEST(ConfigValidator, CheckedInRepositoryIsValidAndCanonicalRoundTrips) {
    const auto report = opk::config::detail::validateRepository(OPK_REPOSITORY_ROOT);

    ASSERT_TRUE(report.ok()) << report.toText();
    opk::config::ValidationReport artifactReport;
    const auto artifacts =
        opk::config::detail::modelArtifactPaths(OPK_REPOSITORY_ROOT, artifactReport);
    ASSERT_TRUE(artifactReport.ok()) << artifactReport.toText();
    for (const auto *directory :
         {"config/models", "config/opchains", "development/examples/byom-blazeface"}) {
        for (const auto &entry : std::filesystem::recursive_directory_iterator(
                 std::filesystem::path(OPK_REPOSITORY_ROOT) / directory)) {
            const auto &path = entry.path();
            if (!entry.is_regular_file() || path.extension() != ".json" ||
                artifacts.contains(path.lexically_normal()))
                continue;

            std::ifstream input(path);
            std::ostringstream content;
            content << input.rdbuf();
            if (path.filename() == "pipeline.json") {
                const auto pipeline =
                    opk::config::validatePipelineJson(content.str(), path.string());
                ASSERT_TRUE(pipeline) << path << '\n' << pipeline.error().toText();
                continue;
            }
            if (path.filename().string().starts_with("model")) {
                const auto descriptor =
                    opk::config::validateModelJson(content.str(), path.string());
                ASSERT_TRUE(descriptor) << path << '\n' << descriptor.error().toText();
                const auto roundTrip = opk::config::validateModelJson(
                    nlohmann::json(*descriptor).dump(), path.string());
                EXPECT_TRUE(roundTrip) << path << '\n'
                                       << (roundTrip ? "" : roundTrip.error().toText());
            } else {
                const auto descriptor =
                    opk::config::validateOpChainJson(content.str(), path.string());
                ASSERT_TRUE(descriptor) << path << '\n' << descriptor.error().toText();
                const auto roundTrip = opk::config::validateOpChainJson(
                    nlohmann::json(*descriptor).dump(), path.string());
                EXPECT_TRUE(roundTrip) << path << '\n'
                                       << (roundTrip ? "" : roundTrip.error().toText());
            }
        }
    }
}

TEST(ConfigValidator, KeywordSpottingExampleMatchesOutputShapeAndLabelOrder) {
    const auto directory =
        std::filesystem::path(OPK_REPOSITORY_ROOT) / "development/examples/keyword-spotting";
    const auto chainPath = directory / "opchain.json";
    const auto chainText = opk::config::detail::readText(chainPath);
    ASSERT_TRUE(chainText) << chainPath << '\n' << chainText.error();
    const auto chain = opk::config::validateOpChainJson(*chainText, chainPath.string());
    ASSERT_TRUE(chain) << chain.error().toText();
    using Op = opk::op::OpChainDescriptor::Op;
    const auto inference = std::ranges::find(chain->ops, "opk-onnx-ops/Inference", &Op::id);
    const auto postprocess =
        std::ranges::find(chain->ops, "opk-std-ops/GenericPostprocess", &Op::id);
    ASSERT_NE(inference, chain->ops.end());
    ASSERT_NE(postprocess, chain->ops.end());
    const auto modelPath = directory / inference->attributes.getString("modelDescriptor");
    const auto modelText = opk::config::detail::readText(modelPath);
    ASSERT_TRUE(modelText) << modelPath << '\n' << modelText.error();
    const auto model = opk::config::validateModelJson(*modelText, modelPath.string());
    ASSERT_TRUE(model) << model.error().toText();
    const auto &parser = postprocess->attributes;
    const auto outputIndex = static_cast<size_t>(parser.getInt("outputTensorIndex"));
    ASSERT_LT(outputIndex, model->outputTensors.size()) << modelPath;
    const auto &labels = parser.getArray("labels");
    EXPECT_EQ(model->outputTensors[outputIndex].shape,
              opk::Shape(1, static_cast<int>(labels.size())));
    const auto expectedLabels = nlohmann::json::array(
        {"yes", "no", "up", "down", "left", "right", "on", "off", "stop", "go", nullptr, nullptr});
    EXPECT_EQ(nlohmann::json(labels), expectedLabels);
}

} // namespace
