#!/usr/bin/env bash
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

# Resolve symlinks so all entry points use the same checkout identity.
opk_workspace_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"

workspace_path_hash() {
    local -r hash_length=8
    local hash
    hash="$(printf '%s' "$opk_workspace_root" | git -C "$opk_workspace_root" hash-object --stdin)" || return 1
    printf '%s\n' "${hash:0:hash_length}"
}

# Compose uses this project name to start and stop the checkout's dev container and optional
# TURN relay together. It also identifies their volumes and local images.
get_compose_project_name() {
    local folder hash
    folder="$(printf '%s' "${opk_workspace_root##*/}" | LC_ALL=C tr 'A-Z' 'a-z' | LC_ALL=C tr -cs 'a-z0-9_-' '-')"
    hash="$(workspace_path_hash)" || return 1
    printf '%s-%s-%s\n' "$1" "${folder:-workspace}" "$hash"
}

get_container_name() {
    local prefix="${OPK_DEV_CONTAINER_NAME:-opk}" folder hash
    if [[ "$1" == rich ]]; then
        prefix="${OPK_RICH_CONTAINER_NAME:-opk-rich}"
    fi
    folder="$(printf '%s' "${opk_workspace_root##*/}" | LC_ALL=C tr -cs 'A-Za-z0-9_.-' '-')"
    hash="$(workspace_path_hash)" || return 1
    printf '%s-%s%s-%s\n' "$prefix" "${folder:-workspace}" "${2:+-$2}" "$hash"
}
