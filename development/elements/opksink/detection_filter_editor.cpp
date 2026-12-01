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

#include "detection_filter_editor.h"
#include "gst/DetectionFilterControl.h"
#include "opk/Tools.h"

#include <filesystem>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <vector>

namespace detection_filter_editor {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;

fs::path filterScriptDirectory() {
    const char *configured = g_getenv("OPK_FILTER_SCRIPT_DIR");
    if (configured && *configured) {
        return fs::absolute(configured);
    }
    const char *project = g_getenv("OPK_PROJECT_ROOT");
    const auto root = project && *project ? fs::absolute(project) : fs::current_path();
    return root / "development/examples/detection-filter";
}

std::map<std::string, fs::path> installedScripts(const fs::path &directory) {
    std::map<std::string, fs::path> scripts;
    for (const auto &entry : fs::directory_iterator(directory)) {
        if (entry.path().extension() == ".py" && fs::is_regular_file(entry.symlink_status())) {
            scripts.emplace(entry.path().filename().string(), entry.path());
        }
    }
    return scripts;
}

fs::path installedScript(const json &request) {
    const auto scripts = installedScripts(filterScriptDirectory());
    const auto script = scripts.find(request.at("script").get<std::string>());
    if (script == scripts.end()) {
        throw std::runtime_error("Select an installed filter script");
    }
    return script->second;
}

struct FilterTarget {
    std::shared_ptr<GstElement> element;
    std::string path;
};

std::vector<FilterTarget> elementsSupportingDetectionFilters(GstElement *pipeline) {
    std::vector<FilterTarget> targets;
    g_autoptr(GstIterator) elements = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue value = G_VALUE_INIT;
    GstIteratorResult next;
    while ((next = gst_iterator_next(elements, &value)) == GST_ITERATOR_OK) {
        auto *element = GST_ELEMENT(g_value_get_object(&value));
        if (g_signal_lookup(opk::listMembersSupportingDetectionFilterSignalName,
                            G_OBJECT_TYPE(element))) {
            g_autofree gchar *path = gst_object_get_path_string(GST_OBJECT(element));
            targets.push_back({{GST_ELEMENT(gst_object_ref(element)), gst_object_unref}, path});
        }
        g_value_unset(&value);
    }
    if (next != GST_ITERATOR_DONE) {
        throw std::runtime_error("Pipeline changed from another source. Open Add filter again.");
    }
    return targets;
}
} // namespace

json inputFilterTargets(GstElement *pipeline) {
    auto targets = json::array();
    for (const auto &target : elementsSupportingDetectionFilters(pipeline)) {
        g_auto(GStrv) memberIds = nullptr;
        g_signal_emit_by_name(
            target.element.get(), opk::listMembersSupportingDetectionFilterSignalName, &memberIds);
        if (memberIds && memberIds[0]) {
            auto ids = json::array();
            for (auto **id = memberIds; *id; ++id) {
                ids.push_back(*id);
            }
            targets.push_back({{"element", GST_ELEMENT_NAME(target.element.get())},
                               {"path", target.path},
                               {"memberIds", ids}});
        }
    }
    return targets;
}

json scriptChoices() {
    auto names = json::array();
    const auto directory = filterScriptDirectory();
    for (const auto &entry : installedScripts(directory)) {
        names.push_back(entry.first);
    }
    return {{"scripts", names}, {"scriptDirectory", directory.string()}};
}

json describeParameters(const json &request) {
    const auto filterScript = installedScript(request);
    const auto library = opk::Tools::DynamicLibraryOpen("opk-python-ops");
    if (!library)
        throw std::runtime_error(library.error().info);
    const std::shared_ptr<void> handle(*library, opk::Tools::DynamicLibraryClose);
    using Describe = bool (*)(const std::string &, std::string &, std::string &);
    const auto describe = opk::Tools::DynamicLibraryGetSymbol<Describe>(
        handle.get(), "opk_describe_filter_parameters");
    if (!describe)
        throw std::runtime_error(describe.error().info);
    std::string description, error;
    if (!(*describe)(filterScript.string(), description, error))
        throw std::runtime_error(error);
    return {{"parameters", json::parse(description)}};
}

json setDetectionFilter(GstElement *pipeline, const json &request) {
    const auto &params = request.at("params");
    if (!params.is_object()) {
        throw std::runtime_error("Parameters must be a JSON object");
    }
    const auto filterScript = installedScript(request);
    const auto memberId = request.at("memberId").get<std::string>();
    if (memberId.find('\0') != std::string::npos) {
        throw std::runtime_error("Invalid filter member ID");
    }
    for (const auto &target : elementsSupportingDetectionFilters(pipeline)) {
        if (request.at("path") == target.path) {
            g_autofree gchar *error = nullptr;
            g_signal_emit_by_name(target.element.get(),
                                  opk::setDetectionFilterSignalName,
                                  memberId.c_str(),
                                  filterScript.c_str(),
                                  params.dump().c_str(),
                                  &error);
            if (error) {
                throw std::runtime_error(error);
            }
            return {{"script", filterScript.filename().string()},
                    {"element", GST_ELEMENT_NAME(target.element.get())},
                    {"memberId", memberId}};
        }
    }
    throw std::runtime_error("The selected filter target is no longer available");
}
} // namespace detection_filter_editor
