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

#include "opk/DetectionFilter.h"
#include "opk/OutputCapability.h"
#include "opk/Tools.h"
#include <atomic>

namespace opk {
using namespace open_perception_kit;

Result<DetectionFilter> loadDetectionFilter(const std::string &filterScript,
                                            const std::string &parameters) {
    const auto opkPythonOpsLibrary = Tools::DynamicLibraryOpen("opk-python-ops");
    if (!opkPythonOpsLibrary)
        return tl::unexpected(opkPythonOpsLibrary.error());
    // Balance the successful library open on every exit path.
    const std::unique_ptr<void, decltype(&Tools::DynamicLibraryClose)> libraryHandle(
        *opkPythonOpsLibrary, Tools::DynamicLibraryClose);
    const auto loadPythonDetectionFilter =
        Tools::DynamicLibraryGetSymbol<decltype(&opk_load_detection_filter)>(
            libraryHandle.get(), "opk_load_detection_filter");
    if (!loadPythonDetectionFilter)
        return tl::unexpected(loadPythonDetectionFilter.error());
    DetectionFilter loadedFilter;
    std::string error;
    if (!(*loadPythonDetectionFilter)(filterScript, parameters, loadedFilter.filter, error))
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, error));
    static std::atomic_uint64_t nextRevision{1};
    loadedFilter.m_revision = nextRevision.fetch_add(1);
    return loadedFilter;
}

std::set<uint64_t> previouslyFilteredObjectIds(const FrameResults &results,
                                               const std::string &inputProducer,
                                               const std::string &inputPayloadType) {
    std::set<uint64_t> excludedObjects;
    results.for_each<metadata::FilteredDetectionsT>([&](const auto &record) {
        if (record.source_producer == inputProducer &&
            record.source_payload_type == inputPayloadType) {
            excludedObjects.insert(record.filtered_object_ids.begin(),
                                   record.filtered_object_ids.end());
        }
    });
    return excludedObjects;
}

Result<std::vector<bool>>
filterDetections(FrameResults &frameResults,
                 const std::vector<DetectionInfo> &detectionsInFilteringScope,
                 const DetectionFilter &activeFilter,
                 const std::string &filteringMemberId) {
    if (detectionsInFilteringScope.empty())
        return std::vector<bool>{};
    auto filterResults = activeFilter.filter(frameResults, detectionsInFilteringScope);
    if (!filterResults)
        return tl::unexpected(OPK_ERROR(filterResults.error().flag,
                                        fmt::format("Filter {} (revision {}): {}",
                                                    filteringMemberId,
                                                    activeFilter.m_revision,
                                                    filterResults.error().info)));
    if (filterResults->size() != detectionsInFilteringScope.size())
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, "Invalid filter decision count"));
    std::map<std::string, std::vector<uint64_t>> excludedObjectIds;
    for (size_t index = 0; index < detectionsInFilteringScope.size(); ++index) {
        if (!(*filterResults)[index])
            excludedObjectIds[detectionsInFilteringScope[index].m_producer].push_back(
                detectionsInFilteringScope[index].m_objectId);
    }
    for (auto &[source, ids] : excludedObjectIds) {
        metadata::FilteredDetectionsT record;
        record.layer = std::make_unique<metadata::LayerInfoT>();
        record.layer->producer = makeProducerInfo(filteringMemberId, {}, {});
        record.source_producer = source;
        record.source_payload_type = outputCapability<metadata::BoxDetectionsT>().payloadType;
        record.policy_revision = activeFilter.m_revision;
        record.filtered_object_ids = std::move(ids);
        frameResults.add(std::move(record));
    }
    return filterResults;
}
} // namespace opk
