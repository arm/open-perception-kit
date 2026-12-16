/*
 * SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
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

#include "opk/DetectionFilter.h"

#include "TrackState.h"
#include "opk/FrameResults.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace opk::tracker {

enum class AssociationMode { Hybrid, Iou, Embedding };

namespace Defaults {
inline constexpr float iouThreshold = 0.3f;
inline constexpr int maxMissedFrames = 5;
inline constexpr int minHitsToConfirm = 5;
inline constexpr bool appendIdentityIdToText = true;
inline constexpr bool useEmbeddings = false;
inline constexpr const char *embeddingSpaceId = "";
inline constexpr const char *embeddingProducerId = "";
inline constexpr float embeddingWeight = 0.5f;
inline constexpr float minCosineSimilarity = 0.0f;
inline constexpr float reidReassociateThreshold = 0.65f;
inline constexpr float dormantTrackHistorySeconds = 8.0f;
inline constexpr float traceHistorySeconds = 5.0f;
inline constexpr float kalmanDtFallback = 1.0f / 30.0f;
inline constexpr bool kalmanDtForceFallback = false;
inline constexpr float kalmanInitialCovariancePos = 100.0f;
inline constexpr float kalmanInitialCovarianceVel = 25.0f;
inline constexpr float kalmanProcessNoisePos = 0.1f;
inline constexpr float kalmanProcessNoiseVel = 0.05f;
inline constexpr float kalmanMeasurementNoisePos = 20.0f;
inline constexpr const char *inferId = "";
inline constexpr bool useKalman = true;
inline constexpr bool emitPredictedDetections = true;
inline constexpr bool emitTrace = true;
inline constexpr AssociationMode associationMode = AssociationMode::Hybrid;
} // namespace Defaults

struct Config {
    opk::FiltersSnapshot runtimeFilterUpdates{};
    std::vector<std::string> inputProducers;
    float iouThreshold = Defaults::iouThreshold;
    int maxMissedFrames = Defaults::maxMissedFrames;
    int minHitsToConfirm = Defaults::minHitsToConfirm;
    bool appendIdentityIdToText = Defaults::appendIdentityIdToText;
    bool useEmbeddings = Defaults::useEmbeddings;
    std::string embeddingSpaceId = Defaults::embeddingSpaceId;
    std::string embeddingProducerId = Defaults::embeddingProducerId;
    float embeddingWeight = Defaults::embeddingWeight;
    float minCosineSimilarity = Defaults::minCosineSimilarity;
    float reidReassociateThreshold = Defaults::reidReassociateThreshold;
    float dormantTrackHistorySeconds = Defaults::dormantTrackHistorySeconds;
    float traceHistorySeconds = Defaults::traceHistorySeconds;
    float kalmanDtFallback = Defaults::kalmanDtFallback;
    bool kalmanDtForceFallback = Defaults::kalmanDtForceFallback;
    float kalmanInitialCovariancePos = Defaults::kalmanInitialCovariancePos;
    float kalmanInitialCovarianceVel = Defaults::kalmanInitialCovarianceVel;
    float kalmanProcessNoisePos = Defaults::kalmanProcessNoisePos;
    float kalmanProcessNoiseVel = Defaults::kalmanProcessNoiseVel;
    float kalmanMeasurementNoisePos = Defaults::kalmanMeasurementNoisePos;
    std::string inferId = Defaults::inferId;
    std::string producerInstanceId;
    bool useKalman = Defaults::useKalman;
    bool emitPredictedDetections = Defaults::emitPredictedDetections;
    bool emitTrace = Defaults::emitTrace;
    AssociationMode associationMode = Defaults::associationMode;
};

inline std::string filterProducerId(const Config &config) {
    return config.inferId + "/" + config.producerInstanceId + "/input";
}

class KalmanDeltaTimeTracking {
  public:
    void reset() {
        lastFrameRunningTimeMs.reset();
        resolvedKalmanDt = Defaults::kalmanDtFallback;
        elapsedTrackerTimeMs = 0.0;
        usingKalmanDtFallback = false;
        forcedKalmanDtFallback = false;
        fallbackTimeDelta = true;
    }

    void update(std::optional<uint64_t> runningTimeMs, const Config &config) {
        const bool hasPreviousFrameTimestamp = lastFrameRunningTimeMs.has_value();
        const bool hasCurrentFrameTimestamp = runningTimeMs.has_value();
        const bool hasRunningTimeDelta = hasPreviousFrameTimestamp && hasCurrentFrameTimestamp &&
                                         *runningTimeMs > *lastFrameRunningTimeMs;
        const double runningTimeDeltaMs =
            hasRunningTimeDelta ? static_cast<double>(*runningTimeMs - *lastFrameRunningTimeMs)
                                : static_cast<double>(config.kalmanDtFallback) * 1'000.0;
        // Lifecycle time follows valid media timing even when Kalman fallback is forced.
        elapsedTrackerTimeMs += runningTimeDeltaMs;
        fallbackTimeDelta = !hasRunningTimeDelta;

        forcedKalmanDtFallback = config.kalmanDtForceFallback;
        usingKalmanDtFallback = forcedKalmanDtFallback || !hasRunningTimeDelta;
        resolvedKalmanDt = usingKalmanDtFallback
                               ? config.kalmanDtFallback
                               : static_cast<float>(runningTimeDeltaMs) / 1'000.0f;
        if (runningTimeMs.has_value()) {
            lastFrameRunningTimeMs = runningTimeMs;
        } else {
            lastFrameRunningTimeMs.reset();
        }
    }

    float effectiveKalmanDt() const {
        return resolvedKalmanDt;
    }

    double trackerTimeMs() const {
        return elapsedTrackerTimeMs;
    }

    bool usesFallback() const {
        return usingKalmanDtFallback;
    }

    bool fallbackForced() const {
        return forcedKalmanDtFallback;
    }
    bool lifecycleUsesFallback() const {
        return fallbackTimeDelta;
    }

  private:
    std::optional<uint64_t> lastFrameRunningTimeMs;
    float resolvedKalmanDt = Defaults::kalmanDtFallback;
    double elapsedTrackerTimeMs = 0.0;
    bool usingKalmanDtFallback = false;
    bool forcedKalmanDtFallback = false;
    bool fallbackTimeDelta = true;
};

using TrackId = uint64_t;
using DetectionIndex = size_t;
using DetectionTrackAssignments = std::map<DetectionIndex, TrackId>;
using TrackIdList = std::vector<TrackId>;
using ActiveTrackMap = std::map<TrackId, TrackState>;
using DormantTrackMap = std::map<TrackId, DormantTrackState>;

using EmbeddingBatch = std::map<uint64_t, const open_perception_kit::metadata::ObjectEmbeddingT *>;
using DetectionBatch = std::vector<const open_perception_kit::metadata::BoxDetectionT *>;
using TrackMatch = std::pair<DetectionIndex, TrackId>;

struct AssociationResult {
    std::vector<TrackMatch> matches;
    std::map<DetectionIndex, open_perception_kit::metadata::TrackAssociationT>
        associationsByDetection;
    std::vector<DetectionIndex> unmatchedDetections;
};

class Tracker {
  public:
    /// Uses the startup filter until the input receives a runtime filter update.
    explicit Tracker(opk::DetectionFilter startupFilter = {});
    /**
     * @brief Resets tracker runtime state.
     */
    void reset();
    bool hasHistory() const {
        return !activeTracks.empty() || !inactiveTracks.empty();
    }

    /// Borrowed from config's immutable runtime snapshot or this tracker's startup policy.
    const opk::DetectionFilter &effectiveFilter(const Config &config) const;

    const KalmanDeltaTimeTracking &kalmanDeltaTimeTracking() const;

    /**
     * @brief Processes one FrameResults frame through the tracking pipeline.
     * @param frameResults Generated metadata for the current frame.
     * @param config Tracker runtime configuration.
     * @param runningTimeMs Frame running time in milliseconds, or nullopt when unavailable.
     * @return A filter error if selection fails before tracking, otherwise success.
     */
    opk::Result<void> process(open_perception_kit::FrameResults &frameResults,
                              const Config &config,
                              std::optional<uint64_t> runningTimeMs);

  private:
    const opk::DetectionFilter configuredFilter;
    // Keep Kalman state and trace history in one pixel basis until reset.
    std::unique_ptr<open_perception_kit::metadata::ImageSpaceT> imageSpace;
    ActiveTrackMap activeTracks;
    DormantTrackMap inactiveTracks;
    TrackId nextTrackId = 1;
    uint64_t currentFrameIndex = 0;
    std::string sessionId;
    KalmanDeltaTimeTracking kalmanDeltaTime;
};

} // namespace opk::tracker
