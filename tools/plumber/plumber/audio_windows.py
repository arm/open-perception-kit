# SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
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

def valid_audio_window(window: dict) -> bool:
    def unsigned(value): return type(value) is int and 0 <= value <= 0xffffffffffffffff
    if (window.get("ambiguousAudioWindow") or window.get("ambiguousAudioSession") or window.get("ambiguousSubject")
            or not unsigned(window.get("id")) or window["id"] == 0
            or not isinstance(window.get("sourceId"), str) or not window["sourceId"]
            or not isinstance(window.get("sessionId"), str) or not window["sessionId"]
            or not unsigned(window.get("segmentIndex")) or window["segmentIndex"] == 0
            or not unsigned(window.get("sampleRateHz")) or not 0 < window["sampleRateHz"] <= 0xffffffff
            or not unsigned(window.get("windowStartSample")) or not unsigned(window.get("windowEndSample"))
            or window["windowEndSample"] <= window["windowStartSample"]
            or not isinstance(window.get("discontinuity"), bool)):
        return False
    first, last = window.get("windowStartTsNs"), window.get("windowEndTsNs")
    return first is None and last is None or unsigned(first) and unsigned(last) and first < last


def distance_audio_window(gt_item: dict, out_item: dict, *_context) -> float:
    left, right = gt_item["data"], out_item["data"]
    if not valid_audio_window(left) or not valid_audio_window(right):
        return 1.0
    # Observation IDs and session tokens are local to each independent run.
    return float(any(left[key] != right[key] for key in (
        "sourceId", "segmentIndex", "sampleRateHz", "windowStartSample", "windowEndSample",
        "windowStartTsNs", "windowEndTsNs", "discontinuity")))
