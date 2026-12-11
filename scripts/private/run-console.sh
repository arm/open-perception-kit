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

set -euo pipefail

usage() {
    cat << 'EOF'
Usage:
  run-console [up|down] [-h|--help]

Starts or stops the rich console development environment in Docker.

Commands:
  up        Build (if needed) and start the stack
  down      Stop and remove the stack
  (none)    Toggle: if running -> down, else -> up

Options:
  -h, --help   Show this help

Examples:
  run-console up
  run-console down
  run-console
EOF
}

# Ensure we run from repo root even if script is called elsewhere
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

DC_KIND="rich"
source "${SCRIPT_DIR}/workspace-name.sh"
CONTAINER_NAME="$(get_container_name rich)"
project="$(get_compose_project_name opk-rich)"

HOST_UID="$(id -u)"
HOST_GID="$(id -g)"
export HOST_UID HOST_GID
export HF_TOKEN="${HF_TOKEN-}"
export HF_DOWNLOAD_CACHEBUST
HF_DOWNLOAD_CACHEBUST="$("${REPO_ROOT}/scripts/private/generate-hf-download-cachebust.sh")"

cd "${REPO_ROOT}"

# Compose files used for lifecycle commands
COMPOSE_FILES=(
    -f .devcontainer/compose.devcont.yaml
    -f .devcontainer/docker-compose."${DC_KIND}".yaml
    -f .devcontainer/docker-compose."${DC_KIND}".workspace.yaml
    -f .devcontainer/docker-compose."${DC_KIND}".video.yaml
    -f .devcontainer/docker-compose."${DC_KIND}".audio.yaml
    -f .devcontainer/docker-compose."${DC_KIND}".shared_memory.yaml
    -f .devcontainer/docker-compose."${DC_KIND}".network.yaml
)

COMPOSE_ENV_ARGS=()
if [[ -f "${REPO_ROOT}/.env" ]]; then
    COMPOSE_ENV_ARGS=(--env-file "${REPO_ROOT}/.env")
fi

do_up() {
    if [[ -z "${OPK_RICH_CONFIGS_MOUNT:-}" && -d "${HOME}/configs" ]]; then
        export OPK_RICH_CONFIGS_MOUNT="${HOME}/configs"
    fi
    if [[ -z "${OPK_RICH_WORK_TREE_MOUNT:-}" && -d "${REPO_ROOT}/../opk-work-tree" ]]; then
        export OPK_RICH_WORK_TREE_MOUNT="${REPO_ROOT}/../opk-work-tree"
    fi

    ./.devcontainer/platform_init.sh \
        opk-dev-rich "${OPK_PICAMERA:-disabled}" enabled "${DC_KIND}"
    bash ./scripts/private/build-dev-base.sh

    # Compose 5.1 compares image digests, including BuildKit's timestamped attestations.
    BUILDX_NO_DEFAULT_ATTESTATIONS=1 docker compose -p "$project" "${COMPOSE_ENV_ARGS[@]}" "${COMPOSE_FILES[@]}" \
        up -d --no-deps --build --remove-orphans opk-dev-rich
}

do_down() {
    printf 'services: {coturn: {image: coturn/coturn}}\n' | docker compose -p "$project" -f - down --remove-orphans
}

cmd="${1:-}"

case "${cmd}" in
    -h | --help)
        usage
        exit 0
        ;;
    down)
        do_down
        ;;
    up)
        do_up
        ;;
    "")
        running_name="$(docker ps --filter "label=com.docker.compose.project=$project" \
            --filter label=com.docker.compose.service=opk-dev-rich \
            --filter label=com.docker.compose.oneoff=False --format '{{.Names}}')"
        if [[ "$running_name" == "$CONTAINER_NAME" ]]; then
            do_down
        else
            do_up
        fi
        ;;
    *)
        echo "Error: unknown argument '${cmd}'" >&2
        echo >&2
        usage >&2
        exit 2
        ;;
esac
