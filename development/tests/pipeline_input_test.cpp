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
#include "opk/InferenceRegion.h"
#include "pipeline_input.h"
#include <gtest/gtest.h>

namespace {
using namespace opk::pipeline_input;
using Json = nlohmann::json;

Json request() {
    return {{"type", "pipeline_input"},
            {"version", "1.0.0"},
            {"requestId", "r-1"},
            {"configurationId", 7},
            {"operation", "get"},
            {"target", {{"elementPath", {"video", "infer"}}, {"port", "roi"}}}};
}

void expectError(const std::string &text, const std::string &code) {
    const auto parsed = parseRequest(text);
    ASSERT_FALSE(parsed) << text;
    EXPECT_EQ(parsed.error().code, code);
    EXPECT_FALSE(parsed.error().message.empty());
}

TEST(PipelineInput, GetSetNullAndCorrelatedSchemaConformingResults) {
    auto message = request();
    for (const bool set : {false, true}) {
        message["operation"] = set ? "set" : "get";
        if (set)
            message["value"] = nullptr;
        const auto parsed = parseRequest(message.dump());
        ASSERT_TRUE(parsed);
        EXPECT_EQ(parsed->elementPath, (std::vector<std::string>{"video", "infer"}));
        EXPECT_EQ(parsed->valueJson, set ? "null" : "");
        for (const auto &source :
             {std::optional<SourceDimensions>{}, std::optional(SourceDimensions{65, 47})}) {
            const InputSnapshot snapshot{nullptr, source, "infer", "different-infer-id"};
            const auto result = makeResult(*parsed, snapshot);
            EXPECT_TRUE(validateResult(result));
            EXPECT_EQ(result["status"], set ? "accepted" : "snapshot");
            for (const auto *const field :
                 {"requestId", "configurationId", "target", "operation", "version"})
                EXPECT_EQ(result[field], message[field]);
            auto invalid = result;
            invalid["status"] = set ? "snapshot" : "accepted";
            EXPECT_FALSE(validateResult(invalid));
            invalid = result;
            invalid["source"]["width"] = 0;
            EXPECT_FALSE(validateResult(invalid));
            invalid = result;
            invalid["error"] = {{"code", "busy"}, {"message", "Queue full"}};
            EXPECT_FALSE(validateResult(invalid));
        }
        const auto rejected =
            makeRejection(*parsed, {"source-mismatch", "Source dimensions have changed"});
        EXPECT_TRUE(validateResult(rejected));
        auto invalid = rejected;
        invalid["value"] = nullptr;
        EXPECT_FALSE(validateResult(invalid));
    }
    message["expectedSource"] = {{"width", 1}, {"height", 1}};
    EXPECT_TRUE(parseRequest(message.dump())); // A reset may carry a well-typed, ignored guard.
    EXPECT_FALSE(validateResult(request()));
}

TEST(PipelineInput, ClosedEnvelopeTypedErrorsAndNoCoercionOrOverflow) {
    auto message = request();
    message["type"] = "model_toggle";
    expectError(message.dump(), "unsupported-type");
    message = request();
    message["version"] = "1.0.1";
    expectError(message.dump(), "unsupported-version");
    message["version"] = 1;
    expectError(message.dump(), "unsupported-version");
    message = request();
    message["operation"] = "emit";
    expectError(message.dump(), "invalid-operation");
    message = request();
    message["target"]["port"] = "active";
    expectError(message.dump(), "unsupported-port");
    message = request();
    message["operation"] = "set";
    expectError(message.dump(), "missing-value");
    for (const auto &value : {Json(nullptr), Json(false), Json(12), Json("null")}) {
        message = request();
        message["value"] = value;
        expectError(message.dump(), "invalid-request");
    }
    for (const auto *const field : {"extra", "signal", "property"}) {
        message = request();
        message[field] = "roi";
        expectError(message.dump(), "invalid-request");
        message = request();
        message["target"][field] = "roi";
        expectError(message.dump(), "invalid-request");
    }
    for (const auto &id : {Json(""), Json(std::string(129, 'x')), Json(1), Json("a\nb")}) {
        message = request();
        message["requestId"] = id;
        expectError(message.dump(), "invalid-request");
    }
    for (const auto &id :
         {Json("7"), Json(-1), Json(1.5), Json(1e100), Json(true), Json(nullptr)}) {
        message = request();
        message["configurationId"] = id;
        expectError(message.dump(), "invalid-request");
    }
    for (const uint64_t id : {uint64_t{0}, UINT64_MAX}) {
        message = request();
        message["configurationId"] = id;
        const auto parsed = parseRequest(message.dump());
        ASSERT_TRUE(parsed);
        EXPECT_EQ(parsed->configurationId, id);
    }
    for (const auto &path : {Json::array(),
                             Json::array({""}),
                             Json::array({1}),
                             Json("infer"),
                             Json(std::vector<std::string>(17, "bin"))}) {
        message = request();
        message["target"]["elementPath"] = path;
        expectError(message.dump(), "invalid-request");
    }
    message = request();
    message["operation"] = "set";
    message["value"] = {{"x", 0}, {"y", 0}, {"width", 1}, {"height", 1}, {"units", "pixels"}};
    expectError(message.dump(), "invalid-source");
    for (const auto &dimension : {Json(0),
                                  Json(-1),
                                  Json(4294967296ULL),
                                  Json(1e100),
                                  Json(1.5),
                                  Json("65"),
                                  Json(true),
                                  Json(nullptr)}) {
        message["expectedSource"] = {{"width", dimension}, {"height", 47}};
        expectError(message.dump(), "invalid-source");
    }
    message["expectedSource"] = {{"width", 65}};
    expectError(message.dump(), "invalid-source");
    message["expectedSource"] = {{"width", 65}, {"height", 47}, {"extra", 1}};
    expectError(message.dump(), "invalid-source");
}

TEST(PipelineInput, StrictRawDuplicatesPerObjectAndBoundedParsing) {
    EXPECT_FALSE(parseControlMessage(R"({"type":"pipeline_input","type":"model_toggle"})"));
    EXPECT_FALSE(parseControlMessage(std::string(33, '[') + "0" + std::string(33, ']')));
    EXPECT_FALSE(parseControlMessage(std::string(MaxControlMessageBytes + 1, ' ')));
    EXPECT_TRUE(parseControlMessage(R"({"type":"model_toggle","name":"model"})" +
                                    std::string(MaxRequestBytes, ' ')));
    expectError("[]", "invalid-request");
    expectError("{", "invalid-json");
    expectError(request().dump() + "{}", "invalid-json");
    expectError("/* comment */" + request().dump(), "invalid-json");
    expectError(std::string(MaxRequestBytes + 1, ' '), "request-too-large");
    expectError(std::string(33, '[') + "0" + std::string(33, ']'), "nesting-too-deep");
    expectError(std::string(32, '[') + "0" + std::string(32, ']'), "invalid-request");
    expectError(std::string(3000, '['), "nesting-too-deep");
    for (const auto *const duplicate : {R"({"type":"pipeline_input","type":"pipeline_input"})",
                                        R"({"target":{"port":"roi","port":"roi"}})",
                                        R"({"value":{"x":0,"\u0078":1}})",
                                        R"({"expectedSource":{"width":1,"width":2}})",
                                        R"({"items":[{"x":1,"x":2}]})"})
        expectError(duplicate, "duplicate-key");
    // Repeated names in sibling objects are legitimate, unlike duplicate keys within one object.
    auto message = request();
    message["operation"] = "set";
    message["value"] = {{"x", 0}, {"y", 0}, {"width", 1}, {"height", 1}};
    message["expectedSource"] = {{"width", 65}, {"height", 47}};
    EXPECT_TRUE(parseRequest(message.dump()));
    const auto padded = message.dump() + std::string(MaxRequestBytes - message.dump().size(), ' ');
    EXPECT_TRUE(parseRequest(padded));
}

TEST(PipelineInput, RoiStructuralRulesAgreeWithNativeParserWithoutOwningGeometry) {
    auto message = request();
    message["operation"] = "set";
    message["expectedSource"] = {{"width", 65}, {"height", 47}};
    for (const auto *const value :
         {"null",
          R"({"x":0.25,"y":0.25,"width":0.5,"height":0.5})",
          R"({"x":0,"y":0,"width":1,"height":1,"units":"normalized"})",
          R"({"x":16.0,"y":12,"width":33,"height":23,"units":"pixels"})"}) {
        message["value"] = Json::parse(value);
        const auto parsed = parseRequest(message.dump());
        ASSERT_TRUE(parsed) << value;
        const auto native = opk::InferenceRegion::parse(parsed->valueJson.c_str());
        ASSERT_TRUE(native);
        EXPECT_TRUE(validateResult(makeResult(
            *parsed, {Json::parse(native->json()), SourceDimensions{65, 47}, "infer", "stage"})));
    }
    for (const auto *const value :
         {"false",
          "[]",
          "{}",
          R"({"x":0,"y":0,"width":0,"height":1})",
          R"({"x":0,"y":0,"width":1,"height":1,"units":null})",
          R"({"x":0.5,"y":0,"width":1,"height":1,"units":"pixels"})",
          R"({"x":0,"y":0,"width":4294967296,"height":1,"units":"pixels"})"}) {
        message["value"] = Json::parse(value);
        EXPECT_FALSE(parseRequest(message.dump())) << value;
        EXPECT_FALSE(opk::InferenceRegion::parse(value)) << value;
    }
    // Endpoint relationships and negotiated pixel rounding remain exclusively native.
    message["value"] = {{"x", 0.75}, {"y", 0}, {"width", 0.5}, {"height", 1}};
    const auto parsed = parseRequest(message.dump());
    ASSERT_TRUE(parsed);
    EXPECT_FALSE(opk::InferenceRegion::parse(parsed->valueJson.c_str()));
}
} // namespace
