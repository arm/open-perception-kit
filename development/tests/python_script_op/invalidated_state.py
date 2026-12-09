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

observations = []
calls = 0


def process(env, tensors, context):
    global calls
    index = {"before": 0, "affected": 1, "sibling": 2}[context.producer_info.instanceId.split("/")[-1]]
    invalidated, failure, expected_count = tensors[index].array[calls]
    calls += 1
    assert context.inputs_invalidated is bool(invalidated)
    assert context.image["width"] == context.image["frame_width"] == 16
    if index == 1:
        assert context.input_producers["input"] == "upstream/boxes"
    if failure == 1:
        raise RuntimeError("deliberate callback failure")
    if failure == 2:
        return 7  # Intentional invalid return: failure must retain the pending notification.
    if context.inputs_invalidated:
        observations.clear()
    observations.append(42)
    assert len(observations) == expected_count, (len(observations), expected_count)
    # Deliberately no outputs: consumers still need invalidation notifications.
    return None
