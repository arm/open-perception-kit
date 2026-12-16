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
#include "gst/Tools.h"
#include "opk/DetectionFilter.h"
#include "opk/Tools.h"

#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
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
    if (project && *project)
        return fs::absolute(project) / "config/filters";
#ifdef OPK_INSTALLED_FILTER_SCRIPT_DIR
    return OPK_INSTALLED_FILTER_SCRIPT_DIR;
#else
    return fs::current_path() / "config/filters";
#endif
}

std::set<std::string> installedScripts(const fs::path &directory) {
    std::set<std::string> scripts;
    if (!fs::exists(directory))
        return scripts;
    for (const auto &entry : fs::directory_iterator(directory)) {
        if (entry.path().extension() == ".py" && fs::is_regular_file(entry.symlink_status())) {
            scripts.insert(entry.path().filename().string());
        }
    }
    return scripts;
}

fs::path installedScript(const std::string &scriptName) {
    const auto directory = filterScriptDirectory();
    if (!installedScripts(directory).contains(scriptName)) {
        throw std::runtime_error("Select an installed filter script");
    }
    return directory / scriptName;
}

// Copy the ID under the object lock because an OpChain reload retires it.
std::string filterTargetId(GstElement *element) {
    g_autoptr(GMutexLocker) lock = g_mutex_locker_new(GST_OBJECT_GET_LOCK(element));
    auto *id =
        static_cast<gchar *>(g_object_get_data(G_OBJECT(element), opk::detectionFilterTargetIdKey));
    if (!id) {
        id = g_uuid_string_random();
        g_object_set_data_full(G_OBJECT(element), opk::detectionFilterTargetIdKey, id, g_free);
    }
    return id;
}

std::vector<std::shared_ptr<GstElement>> elementsSupportingDetectionFilters(GstElement *pipeline) {
    std::vector<std::shared_ptr<GstElement>> targets;
    g_autoptr(GstIterator) elements = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue value = G_VALUE_INIT;
    GstIteratorResult next;
    while ((next = gst_iterator_next(elements, &value)) == GST_ITERATOR_OK) {
        auto *element = GST_ELEMENT(g_value_get_object(&value));
        const auto *membersProperty = g_object_class_find_property(
            G_OBJECT_GET_CLASS(element), opk::membersSupportingDetectionFilterProperty);
        if (membersProperty && G_PARAM_SPEC_VALUE_TYPE(membersProperty) == G_TYPE_STRV &&
            g_signal_lookup(opk::setDetectionFilterSignalName, G_OBJECT_TYPE(element))) {
            targets.emplace_back(GST_ELEMENT(gst_object_ref(element)), gst_object_unref);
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
        const auto targetId = filterTargetId(target.get());
        g_auto(GStrv) memberIds = nullptr;
        g_object_get(
            target.get(), opk::membersSupportingDetectionFilterProperty, &memberIds, nullptr);
        if (memberIds && memberIds[0]) {
            auto ids = json::array();
            for (auto **id = memberIds; *id; ++id) {
                ids.push_back(*id);
            }
            g_autofree gchar *path = gst_object_get_path_string(GST_OBJECT(target.get()));
            targets.push_back({{"element", gst::Tools::elementPath(target.get())},
                               {"path", path},
                               {"targetId", targetId},
                               {"memberIds", ids}});
        }
    }
    return targets;
}

json scriptChoices() {
    const auto directory = filterScriptDirectory();
    return {{"scripts", installedScripts(directory)}, {"scriptDirectory", directory.string()}};
}

json describeParameters(const json &request) {
    const auto filterScript = installedScript(request.at("script").get<std::string>());
    const auto library = opk::Tools::DynamicLibraryOpen("opk-python-ops");
    if (!library)
        throw std::runtime_error(library.error().info);
    const std::unique_ptr<void, decltype(&opk::Tools::DynamicLibraryClose)> handle(
        *library, opk::Tools::DynamicLibraryClose);
    using Describe = decltype(&opk_describe_filter_parameters);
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
    const auto scriptName = request.at("script").get<std::string>();
    const auto filterScript =
        scriptName.empty() ? std::string{} : installedScript(scriptName).string();
    const auto memberId = request.at("memberId").get<std::string>();
    if (memberId.find('\0') != std::string::npos) {
        throw std::runtime_error("Invalid filter member ID");
    }
    for (const auto &target : elementsSupportingDetectionFilters(pipeline)) {
        // Keep the selected installation stable between checking its ID and invoking the action.
        auto *const stateMutex = GST_STATE_GET_LOCK(target.get());
        if (!g_rec_mutex_trylock(stateMutex))
            continue;
        const std::unique_ptr<GRecMutex, decltype(&g_rec_mutex_unlock)> stateLock(
            stateMutex, g_rec_mutex_unlock);
        if (request.at("targetId") == filterTargetId(target.get())) {
            g_autofree gchar *error = nullptr;
            g_signal_emit_by_name(target.get(),
                                  opk::setDetectionFilterSignalName,
                                  memberId.c_str(),
                                  filterScript.c_str(),
                                  params.dump().c_str(),
                                  &error);
            if (error) {
                throw std::runtime_error(error);
            }
            return {{"script", scriptName},
                    {"element", gst::Tools::elementPath(target.get())},
                    {"memberId", memberId}};
        }
    }
    throw std::runtime_error("The selected filter target is no longer available or is changing "
                             "state. Reopen Add filter.");
}
} // namespace detection_filter_editor
