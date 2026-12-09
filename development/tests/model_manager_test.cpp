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

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "model_manager.h"
#include "op/OpChainDescriptor.h"
#include "opk/ModelDescriptor.h"

TEST(ModelManager, ExactInputPathsExcludeRootAndRejectForeignOrDetachedElements) {
    gst_init(nullptr, nullptr);
    g_autoptr(GstElement) pipeline = gst_pipeline_new("owner");
    g_autoptr(GstElement) foreign = gst_pipeline_new("foreign");
    for (const auto *const name : {"left", "right"}) {
        GstElement *const bin = gst_bin_new(name);
        ASSERT_TRUE(gst_bin_add(GST_BIN(pipeline), bin));
        GstElement *const element = gst_element_factory_make("identity", "same");
        ASSERT_TRUE(gst_bin_add(GST_BIN(bin), element));
        const Model model({GST_ELEMENT(gst_object_ref(element)), gst_object_unref}, {});
        EXPECT_EQ(model.getElementPath(pipeline),
                  (std::optional(std::vector<std::string>{name, "same"})));
        EXPECT_FALSE(model.getElementPath(foreign));
        ASSERT_TRUE(gst_bin_remove(GST_BIN(bin), element));
        EXPECT_FALSE(model.getElementPath(pipeline));
    }
    const Model registered(ModelData{.m_elementName = "same", .m_metadata = {}, .m_interface = {}});
    EXPECT_FALSE(registered.getElementPath(pipeline));
}

TEST(ModelManager, ReportsOptionalDisplayMetadata) {
    gst_init(nullptr, nullptr);
    g_autoptr(GstElement) sink = gst_element_factory_make("fakesink", nullptr);
    ModelManager manager(sink);
    const ModelData notification{
        .m_elementName = "opkinfer0",
        .m_metadata = {"YoloV11", "YOLOv11n", "Object detection", "ONNX"},
        .m_interface = {.m_requiredInputs = {{"consumer",
                                              "input",
                                              "open_perception_kit.metadata.ObjectEmbeddings",
                                              "embed/output"}},
                        .m_providedOutputs = {{"open_perception_kit.metadata.BoxDetections",
                                               "detector/output"}},
                        .m_upstreamInputProviders = {}},
        .m_active = true};
    manager.registerModel(notification);
    manager.registerModel(notification);
    const auto snapshot = manager.getModelGroups();
    ASSERT_EQ(snapshot.m_modelGroups.size(), 1);
    const auto &model = snapshot.m_modelGroups.front().getModels().front();
    EXPECT_EQ(model.getMetadata().m_name, "YoloV11");
    EXPECT_EQ(model.getMetadata().m_runtime, "ONNX");
    EXPECT_EQ(model.getElementName(), "opkinfer0");
    EXPECT_TRUE(model.isActive());
    EXPECT_EQ(model.getMetadata().m_displayName, "YOLOv11n");
    EXPECT_EQ(model.getMetadata().m_task, "Object detection");
    EXPECT_EQ(model.getInterface().m_providedOutputs, notification.m_interface.m_providedOutputs);
    EXPECT_EQ(model.getRequiredInputs(), notification.m_interface.m_requiredInputs);
    EXPECT_FALSE(model.isConfigured());
    EXPECT_TRUE(model.getOpChainPath().empty());

    manager.registerModel({.m_elementName = "opkinfer0",
                           .m_metadata = {"Replacement", {}, {}, {}},
                           .m_interface = {}});
    const auto replacementSnapshot = manager.getModelGroups();
    const auto &replacement = replacementSnapshot.m_modelGroups.front().getModels().front();
    EXPECT_EQ(replacement.getMetadata().m_name, "Replacement");
    EXPECT_FALSE(replacement.isActive());
    EXPECT_FALSE(replacementSnapshot.m_modelGroups.front().isEditable());
    EXPECT_TRUE(replacement.getInterface().m_requiredInputs.empty());
    EXPECT_TRUE(replacement.getInterface().m_providedOutputs.empty());
    EXPECT_EQ(model.getMetadata().m_name, "YoloV11");
}

TEST(ModelManager, OmitsAbsentDisplayMetadata) {
    gst_init(nullptr, nullptr);
    g_autoptr(GstElement) sink = gst_element_factory_make("fakesink", nullptr);
    ModelManager manager(sink);
    const ModelData modelData{
        .m_elementName = "opkinfer0", .m_metadata = {"Custom", {}, {}, {}}, .m_interface = {}};
    manager.registerModel(modelData);
    const auto snapshot = manager.getModelGroups();
    ASSERT_EQ(snapshot.m_modelGroups.size(), 1);
    const auto &model = snapshot.m_modelGroups.front().getModels().front();
    EXPECT_EQ(model.getMetadata().m_name, "Custom");
    EXPECT_EQ(model.getElementName(), "opkinfer0");
    EXPECT_FALSE(model.isActive());
    EXPECT_TRUE(model.getMetadata().m_displayName.empty());
    EXPECT_TRUE(model.getMetadata().m_task.empty());
    EXPECT_TRUE(model.getMetadata().m_runtime.empty());
    EXPECT_TRUE(model.getInterface().m_providedOutputs.empty());
    EXPECT_TRUE(model.getRequiredInputs().empty());
    EXPECT_FALSE(model.isConfigured());
    EXPECT_TRUE(model.getOpChainPath().empty());
}

TEST(ModelManager, KeepsRuntimeMetadataForDuplicateInternalNames) {
    gst_init(nullptr, nullptr);
    g_autoptr(GstElement) sink = gst_element_factory_make("fakesink", nullptr);
    ModelManager manager(sink);
    manager.registerModel(
        {.m_elementName = "opkinfer-onnx",
         .m_metadata = {"ImageNet", "MobileNetV2", "Image classification", "ONNX"},
         .m_interface = {}});
    manager.registerModel(
        {.m_elementName = "opkinfer-executorch",
         .m_metadata = {"ImageNet", "MobileNetV2", "Image classification", "ExecuTorch"},
         .m_interface = {}});

    std::map<std::string, std::string, std::less<>> runtimes;
    const auto snapshot = manager.getModelGroups();
    for (const auto &group : snapshot.m_modelGroups) {
        for (const auto &model : group.getModels()) {
            runtimes[model.getElementName()] = model.getMetadata().m_runtime;
        }
    }
    EXPECT_EQ(runtimes.at("opkinfer-onnx"), "ONNX");
    EXPECT_EQ(runtimes.at("opkinfer-executorch"), "ExecuTorch");

    // Different bins may contain elements with the same name.
    const std::shared_ptr<GstElement> firstElement(
        gst_element_factory_make("identity", "shared-model"), gst_object_unref);
    const std::shared_ptr<GstElement> secondElement(
        gst_element_factory_make("identity", "shared-model"), gst_object_unref);
    ASSERT_NE(firstElement, nullptr);
    ASSERT_NE(secondElement, nullptr);
    const ModelData firstData{
        .m_elementName = "shared-model",
        .m_metadata = {"NITEC", "NITEC", "Camera contact", "ONNX"},
        .m_interface = {.m_requiredInputs = {},
                        .m_providedOutputs = {{"open_perception_kit.metadata.ObjectEmbeddings",
                                               "first/output"}},
                        .m_upstreamInputProviders = {}}};
    const ModelData secondData{
        .m_elementName = "shared-model",
        .m_metadata = {"YoloV11", "YOLOv11n", "Object detection", "ONNX"},
        .m_interface = {
            .m_requiredInputs = {{"consumer", "input", "payload", "source/output"}},
            .m_providedOutputs = {{"open_perception_kit.metadata.BoxDetections", "second/output"}},
            .m_upstreamInputProviders = {{"payload", "source/output"}}}};
    Model firstModel(firstElement, firstData.m_metadata);
    firstModel.updateModelData(firstData);
    Model secondModel(secondElement, secondData.m_metadata);
    secondModel.updateModelData(secondData);
    const std::vector modelGroups{ModelGroup(firstModel), ModelGroup(secondModel)};
    ModelGroup editedGroup(Model(secondElement, {}));
    editedGroup.refreshRuntimeDataFrom(modelGroups, nullptr);
    const auto &retainedModel = editedGroup.getModels().front();
    EXPECT_EQ(retainedModel.getElement(), secondElement);
    EXPECT_EQ(retainedModel.getMetadata().m_name, secondData.m_metadata.m_name);
    EXPECT_EQ(retainedModel.getMetadata().m_task, secondData.m_metadata.m_task);
    EXPECT_EQ(retainedModel.getInterface().m_requiredInputs,
              secondData.m_interface.m_requiredInputs);
    EXPECT_EQ(retainedModel.getInterface().m_providedOutputs,
              secondData.m_interface.m_providedOutputs);
    EXPECT_EQ(retainedModel.getInterface().m_upstreamInputProviders,
              secondData.m_interface.m_upstreamInputProviders);
}

TEST(ModelManager, DiscoversInstalledModelsByInferenceRole) {
    gst_init(nullptr, nullptr);
    const char *const previousRoot = g_getenv("OPK_PROJECT_ROOT");
    const auto savedRoot = previousRoot ? std::optional<std::string>(previousRoot) : std::nullopt;
    g_autofree gchar *temporaryRoot = g_dir_make_tmp("opk-model-discovery-XXXXXX", nullptr);
    ASSERT_NE(temporaryRoot, nullptr);
    const auto modelDirectory =
        std::filesystem::path(temporaryRoot) / "config" / "models" / "custom";
    std::filesystem::create_directories(modelDirectory);
    std::ofstream(modelDirectory / "model.json") << R"({
        "version": "2.0.0", "name": "custom", "modelFile": "model.bin",
        "dynamicOutput": true,
        "inputTensors": [{"shape": [1], "dataKind": "RawTensorData", "valueType": "Float32"}]
    })";
    std::ofstream(modelDirectory / "model.bin") << "installed";
    std::ofstream(modelDirectory / "model-encoder.json") << R"({
        "version": "2.0.0", "name": "encoder", "modelFile": "encoder.bin",
        "dynamicOutput": true,
        "inputTensors": [{"shape": [1], "dataKind": "RawTensorData", "valueType": "Float32"}]
    })";
    std::ofstream(modelDirectory / "encoder.bin") << "installed";
    const auto embeddedDirectory = modelDirectory.parent_path() / "embedded";
    std::filesystem::create_directories(embeddedDirectory);
    std::ofstream(embeddedDirectory / "opchain.json") << R"({
        "version": "3.0.0", "name": "embedded", "description": "Unverifiable vendor artifact",
        "ops": [{"id": "vendor/inference/Embedded"}]
    })";
    const auto chainPath = modelDirectory / "opchain.json";
    std::ofstream(chainPath) << R"({
        "version": "3.0.0", "name": "custom", "description": "Role-based discovery",
        "ops": [{"id": "vendor/intermediate-process/Prepare", "attributes": {"modelDescriptor": "model-encoder.json"}},
                {"id": "custom-runtime/inference/Execute",
                 "attributes": {"modelDescriptor": "model.json"}}]
    })";
    g_setenv("OPK_PROJECT_ROOT", temporaryRoot, true);
    g_autoptr(GstElement) sink = gst_element_factory_make("fakesink", nullptr);
    ModelManager manager(sink);
    manager.refreshAvailableModels();
    const auto installedModels = manager.getAvailableModels();
    const auto installedDescriptor = opk::op::OpChainDescriptor::fromFile(chainPath.string());
    const auto modelDescriptor =
        opk::ModelDescriptor::fromFile((modelDirectory / "model.json").string());

    std::filesystem::remove(modelDirectory / "encoder.bin");
    manager.refreshAvailableModels();
    const auto missingEncoderModels = manager.getAvailableModels();
    std::ofstream(modelDirectory / "encoder.bin") << "installed";
    std::filesystem::remove(modelDirectory / "model.bin");
    manager.refreshAvailableModels();
    const auto missingModels = manager.getAvailableModels();

    std::ofstream(modelDirectory / "model.bin") << "installed";
    std::ofstream(chainPath) << R"({
        "version": "3.0.0", "name": "custom", "description": "No inference stage",
        "ops": [{"id": "custom-runtime/intermediate-process/Execute",
                 "attributes": {"modelDescriptor": "model.json"}}]
    })";
    manager.refreshAvailableModels();
    const auto nonInferenceModels = manager.getAvailableModels();
    const auto nonInferenceDescriptor = opk::op::OpChainDescriptor::fromFile(chainPath.string());
    if (savedRoot) {
        g_setenv("OPK_PROJECT_ROOT", savedRoot->c_str(), true);
    } else {
        g_unsetenv("OPK_PROJECT_ROOT");
    }
    std::filesystem::remove_all(temporaryRoot);

    ASSERT_TRUE(installedDescriptor.has_value()) << installedDescriptor.error().info;
    ASSERT_TRUE(modelDescriptor.has_value()) << modelDescriptor.error().info;
    ASSERT_EQ(installedModels.size(), 1);
    EXPECT_TRUE(installedModels.contains(chainPath.string()));
    EXPECT_TRUE(missingModels.empty());
    EXPECT_TRUE(missingEncoderModels.empty());
    EXPECT_TRUE(nonInferenceModels.empty());
    EXPECT_TRUE(nonInferenceDescriptor.has_value());
}
