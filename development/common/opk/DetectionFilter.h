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

#pragma once

#include "opk/FrameResults.h"
#include "opk/Result.h"
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace opk {

struct DetectionInfo {
    std::string m_producer;
    uint64_t m_objectId;
};
using DetectionFilterFunction = std::function<Result<std::vector<bool>>(
    open_perception_kit::FrameResults &, const std::vector<DetectionInfo> &)>;
struct DetectionFilter {
    DetectionFilterFunction filter;
    uint64_t m_revision = 0;
};

using MemberFilters =
    std::map<std::string, DetectionFilter>; // The key is the controller's OpChain instanceId for
                                            // opkinfer, or "input" for opktracker.
using FiltersSnapshot = std::shared_ptr<const MemberFilters>;

/// Loads the Python script with JSON parameters and assigns the callback a new policy revision.
Result<DetectionFilter> loadDetectionFilter(const std::string &filterScript,
                                            const std::string &parameters);
/// Collects IDs already excluded in this frame for the specified producer and payload type.
std::set<uint64_t> previouslyFilteredObjectIds(const open_perception_kit::FrameResults &results,
                                               const std::string &inputProducer,
                                               const std::string &inputPayloadType);
/**
 * Runs the filter on the supplied detections and appends exclusions to the frame results.
 * @param frameResults Frame metadata available to the callback and updated with its exclusions.
 * @param detectionsInFilteringScope Producer ID and object ID pairs identifying the input
 * detections this member's filter can exclude. The returned keep mask follows their order.
 * @param activeFilter Callback and policy revision used for this decision.
 * @param filteringMemberId Identity of the member recording the exclusions.
 * @return One flag per candidate in input order. True keeps the candidate.
 */
Result<std::vector<bool>>
filterDetections(open_perception_kit::FrameResults &frameResults,
                 const std::vector<DetectionInfo> &detectionsInFilteringScope,
                 const DetectionFilter &activeFilter,
                 const std::string &filteringMemberId);

} // namespace opk

/// Loads the Python callback into filter using the script path and JSON parameters.
/// Returns false and sets error if loading fails.
extern "C" bool opk_load_detection_filter(const std::string &filterScript,
                                          const std::string &parameters,
                                          opk::DetectionFilterFunction &filter,
                                          std::string &error);

/// Reads keyword parameter descriptions from a local filter script, or sets error on failure.
extern "C" bool opk_describe_filter_parameters(const std::string &filterScript,
                                               std::string &description,
                                               std::string &error);
