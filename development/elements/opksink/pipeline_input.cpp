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
#include "pipeline_input.h"

#include "PipelineInputSchema.h"
#include <jsoncons/json.hpp>
#include <jsoncons/json_filter.hpp>
#include <jsoncons/json_reader.hpp>
#include <jsoncons_ext/jsonschema/draft202012/schema_draft202012.hpp>
#include <jsoncons_ext/jsonschema/jsonschema.hpp>
#include <unordered_set>

namespace opk::pipeline_input {
namespace {

using Json = jsoncons::json;

// Compiled once, exclusively from the embedded local asset. No descriptor bundle or I/O.
const auto &schema() {
    static const auto compiled = [] {
        const auto document = Json::parse(PipelineInputSchema);
        const auto meta = jsoncons::jsonschema::make_json_schema(
            jsoncons::jsonschema::draft202012::schema_draft202012<Json>::get_schema());
        if (!meta.is_valid(document))
            throw std::runtime_error("Invalid pipeline input schema");
        return jsoncons::jsonschema::make_json_schema(document);
    }();
    return compiled;
}

// Reject before forwarding a duplicate key to the DOM decoder. Arrays don't share key sets.
class UniqueKeys final : public jsoncons::json_filter {
  public:
    explicit UniqueKeys(jsoncons::json_visitor &destination) : jsoncons::json_filter(destination) {}

  private:
    JSONCONS_VISITOR_RETURN_TYPE visit_begin_object(jsoncons::semantic_tag tag,
                                                    const jsoncons::ser_context &context,
                                                    std::error_code &error) override {
        keys.emplace_back();
        destination().begin_object(tag, context, error);
        JSONCONS_VISITOR_RETURN;
    }
    JSONCONS_VISITOR_RETURN_TYPE visit_end_object(const jsoncons::ser_context &context,
                                                  std::error_code &error) override {
        keys.pop_back();
        destination().end_object(context, error);
        JSONCONS_VISITOR_RETURN;
    }
    JSONCONS_VISITOR_RETURN_TYPE visit_key(const string_view_type &name,
                                           const jsoncons::ser_context &context,
                                           std::error_code &error) override {
        if (!keys.back().insert(std::string(name)).second)
            throw InputError{"duplicate-key", "Duplicate JSON object key"};
        destination().key(name, context, error);
        JSONCONS_VISITOR_RETURN;
    }
    std::vector<std::unordered_set<std::string>> keys;
};

bool stringEquals(const Json &object, const std::string_view key, const std::string_view value) {
    return object.contains(key) && object.at(key).is_string() &&
           object.at(key).as<std::string_view>() == value;
}

Json parseDocument(const std::string_view text, const size_t limit) {
    if (text.size() > limit)
        throw InputError{"request-too-large", "Control request exceeds its byte limit"};
    jsoncons::json_decoder<Json> decoder;
    UniqueKeys filter(decoder);
    const auto options = jsoncons::json_options{}
                             .max_nesting_depth(MaxNestingDepth)
                             .err_handler(jsoncons::strict_json_parsing{});
    try {
        jsoncons::json_string_reader reader(text, filter, options);
        reader.read();
    } catch (const jsoncons::ser_error &error) {
        if (error.code() == jsoncons::json_errc::max_nesting_depth_exceeded)
            throw InputError{"nesting-too-deep", "JSON nesting exceeds 32 levels"};
        throw InputError{"invalid-json", "Malformed JSON"};
    }
    return decoder.get_result();
}

nlohmann::json resultEnvelope(const InputRequest &request) {
    return {{"type", "pipeline_input_result"},
            {"version", Version},
            {"requestId", request.requestId},
            {"configurationId", request.configurationId},
            {"operation", request.operation == Operation::Get ? "get" : "set"},
            {"target", {{"elementPath", request.elementPath}, {"port", "roi"}}}};
}

} // namespace

tl::expected<nlohmann::json, InputError> parseControlMessage(const std::string_view text) {
    try {
        const auto document = parseDocument(text, MaxControlMessageBytes);
        if (!document.is_object() || !document.contains("type") || !document.at("type").is_string())
            return tl::unexpected(
                InputError{"unsupported-type", "Expected a control message type"});
        // Preserve the legacy DOM API only after strict raw duplicate/depth validation.
        return nlohmann::json::parse(text);
    } catch (const InputError &error) {
        return tl::unexpected(error);
    } catch (...) {
        return tl::unexpected(InputError{"invalid-json", "Invalid control JSON"});
    }
}

tl::expected<InputRequest, InputError> parseRequest(const std::string_view text) {
    if (text.size() > MaxRequestBytes)
        return tl::unexpected(InputError{"request-too-large", "Request exceeds 8192 bytes"});
    try {
        const auto document = parseDocument(text, MaxRequestBytes);
        if (!document.is_object())
            return tl::unexpected(InputError{"invalid-request", "Expected a JSON object"});
        if (!stringEquals(document, "type", "pipeline_input"))
            return tl::unexpected(InputError{"unsupported-type", "Expected pipeline_input"});
        if (!stringEquals(document, "version", Version))
            return tl::unexpected(
                InputError{"unsupported-version", "Expected protocol version 1.0.0"});
        if (!stringEquals(document, "operation", "get") &&
            !stringEquals(document, "operation", "set"))
            return tl::unexpected(InputError{"invalid-operation", "Expected get or set"});
        if (!document.contains("target") || !document.at("target").is_object() ||
            !stringEquals(document.at("target"), "port", "roi"))
            return tl::unexpected(
                InputError{"unsupported-port", "Only the roi input is supported"});
        const bool set = stringEquals(document, "operation", "set");
        if (set && !document.contains("value"))
            return tl::unexpected(
                InputError{"missing-value", "SET requires value, including null for reset"});
        if (!document.contains("configurationId") || !document.at("configurationId").is_uint64())
            return tl::unexpected(
                InputError{"invalid-request", "configurationId must be a uint64 integer"});
        // Only classify source errors here; the authoritative schema owns all shape/range rules.
        if (!schema().is_valid(document)) {
            auto withoutSource = document;
            withoutSource.erase("expectedSource");
            if (set && document.at("value").is_object() &&
                stringEquals(document.at("value"), "units", "pixels"))
                withoutSource["expectedSource"] = Json::parse(R"({"width":1,"height":1})");
            if (schema().is_valid(withoutSource))
                return tl::unexpected(
                    InputError{"invalid-source", "Invalid or missing expectedSource dimensions"});
            return tl::unexpected(
                InputError{"invalid-request", "Request does not match the pipeline input schema"});
        }
        InputRequest request{
            .requestId = document.at("requestId").as<std::string>(),
            .configurationId = document.at("configurationId").as<uint64_t>(),
            .elementPath = document.at("target").at("elementPath").as<std::vector<std::string>>(),
            .operation = set ? Operation::Set : Operation::Get,
            .valueJson = set ? document.at("value").to_string() : "",
            .expectedSource = std::nullopt};
        if (request.valueJson.size() > MaxRoiBytes)
            return tl::unexpected(InputError{"value-too-large", "ROI exceeds 4096 bytes"});
        if (document.contains("expectedSource")) {
            const auto &source = document.at("expectedSource");
            request.expectedSource = SourceDimensions{source.at("width").as<uint32_t>(),
                                                      source.at("height").as<uint32_t>()};
        }
        return request;
    } catch (const InputError &error) {
        return tl::unexpected(error);
    } catch (...) {
        return tl::unexpected(InputError{"internal-error", "Input request parsing failed"});
    }
}

nlohmann::json snapshotFields(const InputSnapshot &snapshot) {
    auto result = nlohmann::json::object();
    result["value"] = snapshot.value;
    result["source"] = {{"available", snapshot.source.has_value()}};
    if (snapshot.source) {
        result["source"]["width"] = snapshot.source->width;
        result["source"]["height"] = snapshot.source->height;
    }
    result["outputIdentity"] = {{"producerId", snapshot.producerId}, {"inferId", snapshot.inferId}};
    return result;
}

nlohmann::json makeResult(const InputRequest &request, const InputSnapshot &snapshot) {
    auto result = resultEnvelope(request);
    result["status"] = request.operation == Operation::Get ? "snapshot" : "accepted";
    result.update(snapshotFields(snapshot));
    return result;
}

nlohmann::json makeRejection(const InputRequest &request, const InputError &error) {
    auto result = resultEnvelope(request);
    result["status"] = "rejected";
    result["error"] = {{"code", error.code}, {"message", error.message}};
    return result;
}

tl::expected<void, InputError> validateResult(const nlohmann::json &result) {
    try {
        const auto document = Json::parse(result.dump());
        if (document.is_object() && stringEquals(document, "type", "pipeline_input_result") &&
            schema().is_valid(document))
            return {};
        return tl::unexpected(
            InputError{"invalid-result", "Result does not match the pipeline input schema"});
    } catch (...) {
        return tl::unexpected(InputError{"internal-error", "Input result validation failed"});
    }
}

} // namespace opk::pipeline_input
