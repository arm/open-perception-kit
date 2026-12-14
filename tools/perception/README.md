<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
SPDX-License-Identifier: Apache-2.0

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    https://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# SDK tooling checks

Use the owner commands and container workflow in
[SDK maintenance](../../docs/arch/sdk-maintenance.md).

`python3 tools/perception/tests/test_inference_region.py` exercises the actual SDK
1.2 reader from commit `e74957816033f319cab6574375ffa7a9c4a0e383`. It requires that
commit's Git history, not just the current generated snapshot. For a shallow clone,
run `git fetch --unshallow origin` before the test. For another checkout missing
that commit, run `git fetch origin e74957816033f319cab6574375ffa7a9c4a0e383`.
The test diagnoses missing history and fails; it never fetches automatically or
silently skips compatibility coverage.
