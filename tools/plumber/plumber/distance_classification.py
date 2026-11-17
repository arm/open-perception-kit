# SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

import math
from open_perception_kit.fb.open_perception_kit.metadata.ClassificationKind import ClassificationKind
from .distance_subject import distance_subject
from .distance_rect import GEOMETRY_THRESHOLD


def is_subjectless_categorical(item: dict) -> bool:
    data = item.get("data", {})
    return (item.get("item_type") == "Classification" and data.get("kind") == ClassificationKind.Categorical
            and data.get("subjectId") is None and data.get("audioWindow") is None)


def valid_classification_audio_window(data: dict) -> bool:
    window = data.get("audioWindow")
    if (not window or data.get("subjectId") is not None or data.get("ambiguousAudioWindow")
            or data.get("ambiguousAudioSession")):
        return False

    def unsigned(value): return type(value) is int and 0 <= value <= 0xffffffffffffffff
    if (not isinstance(window.get("sourceId"), str) or not window["sourceId"]
            or not isinstance(window.get("sessionId"), str) or not window["sessionId"]
            or not unsigned(window.get("segmentIndex")) or window["segmentIndex"] == 0
            or not unsigned(window.get("sampleRateHz")) or not 0 < window["sampleRateHz"] <= 0xffffffff
            or not unsigned(window.get("windowStartSample")) or not unsigned(window.get("windowEndSample"))
            or window["windowEndSample"] <= window["windowStartSample"]
            or not isinstance(window.get("discontinuity"), bool)):
        return False
    first, last = window.get("windowStartTsNs"), window.get("windowEndTsNs")
    return first is None and last is None or unsigned(first) and unsigned(last) and first < last


def distance_classification(gt_item: dict, out_item: dict, _gt_parent_item: dict, _out_parent_item) -> float:
    """Compare classification identity, enforcing correspondence for declared subjects."""
    if gt_item["data"].get("invalidCandidates") or out_item["data"].get("invalidCandidates"):
        return 1.0
    gt_window, out_window = gt_item["data"].get("audioWindow"), out_item["data"].get("audioWindow")
    if gt_window is not None or out_window is not None:
        if not all(valid_classification_audio_window(item["data"]) for item in (gt_item, out_item)):
            return 1.0
        # Session tokens are run-local. Packet validation requires an unambiguous
        # session per logical source; continuity-segment indices remain comparable.
        if any(gt_window[key] != out_window[key] for key in (
                "sourceId", "segmentIndex", "sampleRateHz", "windowStartSample", "windowEndSample",
                "windowStartTsNs", "windowEndTsNs", "discontinuity")):
            return 1.0
    elif not (is_subjectless_categorical(gt_item) and is_subjectless_categorical(out_item)):
        if distance_subject(gt_item, out_item, _gt_parent_item, _out_parent_item) > GEOMETRY_THRESHOLD:
            return 1.0

    g_cands = gt_item.get("data", {}).get("candidates", [])
    o_cands = out_item.get("data", {}).get("candidates", [])
    kind = gt_item["data"].get("kind")
    if kind != out_item["data"].get("kind"):
        return 1.0
    gt_set = gt_item["data"].get("labelSet", "")
    out_set = out_item["data"].get("labelSet", "")
    if not g_cands or not o_cands:
        valid_kind = (kind == ClassificationKind.Categorical and gt_set and gt_set == out_set
                      or kind == ClassificationKind.RecognizedText and not gt_set and not out_set)
        return 0.0 if not g_cands and not o_cands and valid_kind else 1.0
    for candidate in (g_cands[0], o_cands[0]):
        if candidate.get("confidence") is not None and not _valid_probability(candidate["confidence"]):
            return 1.0
    gt_id = g_cands[0].get("classId")
    out_id = o_cands[0].get("classId")
    if kind == ClassificationKind.Categorical and gt_set and out_set and gt_id is not None and out_id is not None:
        return 0.0 if (gt_set, gt_id) == (out_set, out_id) else 1.0
    if kind == ClassificationKind.RecognizedText and not gt_set and not out_set and gt_id is None and out_id is None:
        return 0.0 if g_cands[0].get("text") == o_cands[0].get("text") else 1.0
    return 1.0  # An incomplete categorical identity cannot establish a match.


def _valid_probability(value) -> bool:
    return isinstance(value, (int, float)) and math.isfinite(value) and 0 <= value <= 1


def _contact_outcome(data):
    result = data.get("result")
    if (result is None or not isinstance(result.get("inContact"), bool)
            or (result.get("confidence") is not None and not _valid_probability(result["confidence"]))):
        return None
    return result["inContact"]


def distance_camera_contact(gt_item: dict, out_item: dict, _gt_parent_item: dict, _out_parent_item: dict) -> float:
    if distance_subject(gt_item, out_item, _gt_parent_item, _out_parent_item) > GEOMETRY_THRESHOLD:
        return 1.0
    gt = _contact_outcome(gt_item.get("data", {}))
    out = _contact_outcome(out_item.get("data", {}))
    if gt is None or out is None:
        return 1.0
    return 0.0 if gt == out else 1.0


def distance_person_presence(gt_item: dict, out_item: dict, _gt_parent_item: dict, _out_parent_item) -> float:
    if distance_subject(gt_item, out_item, _gt_parent_item, _out_parent_item) > GEOMETRY_THRESHOLD:
        return 1.0

    gt = gt_item.get("data", {}).get("result")
    out = out_item.get("data", {}).get("result")
    for result in (gt, out):
        if result is None or not isinstance(result.get("personPresent"), bool):
            return 1.0
        yes, no = result.get("yesScore"), result.get("noScore")
        if yes is None and no is None:
            continue
        if not isinstance(yes, (float, int)) or not isinstance(no, (float, int)) or not math.isfinite(yes) or not math.isfinite(no):
            return 1.0
    return 0.0 if gt["personPresent"] == out["personPresent"] else 1.0


def distance_voice_activity(gt_item: dict, out_item: dict, _gt_parent_item: dict, _out_parent_item: dict) -> float:
    gt = gt_item["data"]
    out = out_item["data"]
    if not valid_audio_result(gt, "speechProbability", "speechActive") or not valid_audio_result(out, "speechProbability", "speechActive"):
        return 1.0
    # Match the analyzed interval and decision exactly; tolerate small score differences.
    for key in ("speechActive", "windowStartSample", "windowEndSample",
                "windowStartTsNs", "windowEndTsNs", "discontinuity"):
        if gt[key] != out[key]:
            return 1.0
    return abs(gt["speechProbability"] - out["speechProbability"])


def distance_turn_detection(gt_item: dict, out_item: dict, _gt_parent_item: dict, _out_parent_item: dict) -> float:
    gt = gt_item["data"]
    out = out_item["data"]
    if not valid_audio_result(gt, "turnProbability", "turnComplete") or not valid_audio_result(out, "turnProbability", "turnComplete"):
        return 1.0
    # Compare assessments of the same context, not just their completion probabilities.
    for key in ("turnComplete", "windowStartSample", "windowEndSample",
                "windowStartTsNs", "windowEndTsNs", "discontinuity"):
        if gt[key] != out[key]:
            return 1.0
    return abs(gt["turnProbability"] - out["turnProbability"])


def valid_audio_result(data, probability, decision):
    start, end = data.get("windowStartSample"), data.get("windowEndSample")
    if (not _valid_probability(data.get(probability)) or not isinstance(data.get(decision), bool)
            or not isinstance(start, int) or not isinstance(end, int) or start < 0 or end <= start):
        return False
    first, last = data.get("windowStartTsNs"), data.get("windowEndTsNs")
    return first is None and last is None or isinstance(first, int) and isinstance(last, int) and 0 <= first < last


def distance_pitch(gt_item: dict, out_item: dict, _gt_parent_item: dict, _out_parent_item: dict) -> float:
    gt, out = gt_item["data"], out_item["data"]
    for data in (gt, out):
        # Reuse audio interval checks; periodicity itself is optional for pitch.
        if not valid_audio_result({**data, "score": 0}, "score", "voiced"):
            return 1.0
        score, hz = data.get("periodicity"), data.get("frequencyHz")
        if score is not None and not _valid_probability(score):
            return 1.0
        if data["voiced"]:
            if not isinstance(hz, (int, float)) or not math.isfinite(hz) or hz <= 0:
                return 1.0
        elif hz is not None:
            return 1.0
    for key in ("voiced", "windowStartSample", "windowEndSample",
                "windowStartTsNs", "windowEndTsNs", "discontinuity"):
        if gt[key] != out[key]:
            return 1.0
    a, b = gt.get("periodicity"), out.get("periodicity")
    if (a is None) != (b is None):
        return 1.0
    score_distance = 0.0 if a is None else abs(a - b)
    # Semitone distance: threshold 0.01 permits one cent of frequency difference.
    pitch_distance = abs(12 * (math.log2(gt["frequencyHz"]) - math.log2(out["frequencyHz"]))) if gt["voiced"] else 0.0
    return max(score_distance, pitch_distance)
