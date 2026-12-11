#!/usr/bin/env bash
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
# Stops quick-start containers for the current checkout.
################################################################

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

cd "$REPO_ROOT"
source scripts/private/workspace-name.sh
project="$(get_compose_project_name opk-dev)"

# Compose can remove this project's containers by label even after generated files were cleared.
printf 'services: {coturn: {image: coturn/coturn}}\n' | docker compose -p "$project" -f - down --remove-orphans
rm -f ".cache/$project.env-file"

if [[ "${CI:-}" == true || "${GITHUB_ACTIONS:-}" == true ]]; then
    docker image rm "${OPK_BUILD_BASE_IMAGE:-$project-build-base}" > /dev/null 2>&1 || true
    if [[ -z "${OPK_DEV_IMAGE:-}" ]]; then
        docker image rm "$project-dev" > /dev/null 2>&1 || true
    fi
fi
