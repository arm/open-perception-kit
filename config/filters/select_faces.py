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

from heapq import nlargest
from math import isfinite

from open_perception_kit.fb.open_perception_kit.metadata.BoxDetection import BoxDetectionT
from opk_detection_filter import Candidate, CandidateKey, FilterContext


def filter_candidates(
    candidates: tuple[Candidate[BoxDetectionT], ...],
    context: FilterContext,
    *,
    limit: int,
) -> list[CandidateKey]:
    """Keep the highest-confidence detections. A nonpositive limit selects none."""
    if limit <= 0:
        return []
    scored = (item for item in candidates if isfinite(item.value.confidence))
    ranked = nlargest(limit, scored, key=lambda item: item.value.confidence)
    return [item.key for item in ranked]
