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
# Builds and starts the quick-start development container for the detected host.
################################################################

set -euo pipefail

usage() {
    cat << 'EOF'
Usage:
  start-container.sh [--recreate] [--no-build] [--env-file PATH] [-h|--help]

Builds and starts the OPK quick-start container selected by host detection.

Platform mapping:
  Raspberry Pi 5            -> opk-dev with Pi camera support
  WSL/Linux/macOS           -> opk-dev

The script uses the checked-in devcontainer compose files and generated device
overrides.

Options:
  --recreate  Recreate the selected container even if it is already running
  --no-build  Start from an image already present in Docker
  --env-file PATH
              Pass PATH to Docker Compose for variable interpolation
EOF
}

RECREATE="false"
BUILD_POLICY=always
COMPOSE_ENV_FILE=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --recreate)
            RECREATE="true"
            ;;
        --no-build)
            BUILD_POLICY=never
            ;;
        --env-file)
            if [[ $# -lt 2 ]]; then
                echo "Error: --env-file requires a path." >&2
                exit 2
            fi
            COMPOSE_ENV_FILE="$2"
            shift
            ;;
        -h | --help)
            usage
            exit 0
            ;;
        *)
            echo "Error: unknown argument '${1}'" >&2
            echo >&2
            usage >&2
            exit 2
            ;;
    esac
    shift
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

if ! detect_output="$("${SCRIPT_DIR}/detect-environment.sh" --shell)"; then
    eval "$detect_output"
    echo "Error: unsupported quick-start platform: ${OPK_PLATFORM_NAME:-unknown}" >&2
    if [[ -n "${OPK_UNSUPPORTED_REASON:-}" ]]; then
        echo "Reason: ${OPK_UNSUPPORTED_REASON}" >&2
    fi
    exit 1
fi
eval "$detect_output"
export OPK_DEV_CONTAINER_NAME OPK_PICAMERA
export HF_TOKEN="${HF_TOKEN-}"
export HF_DOWNLOAD_CACHEBUST
HF_DOWNLOAD_CACHEBUST="$("${REPO_ROOT}/scripts/private/generate-hf-download-cachebust.sh")"
CONTAINER_READY_FILE="/tmp/opk-development-entrypoint-ready"

source "${REPO_ROOT}/scripts/private/workspace-name.sh"
project="$(get_compose_project_name opk-dev)"
if [[ -n "$COMPOSE_ENV_FILE" && "$COMPOSE_ENV_FILE" != /* ]]; then
    COMPOSE_ENV_FILE="$PWD/$COMPOSE_ENV_FILE"
fi

BUILD_FILES=(-f .devcontainer/compose.devcont.yaml)
if [[ -n "${OPK_DEV_CACHE_FROM:-}" ]]; then
    BUILD_FILES+=(-f .devcontainer/docker-compose.devcont.registry-cache.yaml)
fi
if [[ "${OPK_PLATFORM_ID}" == macos ]]; then
    BUILD_FILES+=(-f .devcontainer/docker-compose.devcont.macos-cache.yaml)
fi
COMPOSE_FILES=(
    -f .devcontainer/compose.devcont.yaml
    -f .devcontainer/docker-compose.devcont.workspace.yaml
    -f .devcontainer/docker-compose.devcont.video.yaml
    -f .devcontainer/docker-compose.devcont.audio.yaml
    -f .devcontainer/docker-compose.devcont.shared_memory.yaml
    -f .devcontainer/docker-compose.devcont.platform.yaml
    -f .devcontainer/docker-compose.devcont.network.yaml
)

require_docker() {
    if ! command -v docker > /dev/null 2>&1; then
        echo "Error: docker is not installed or not on PATH." >&2
        echo "Install Docker for this platform, then rerun ./scripts/quick_start.sh." >&2
        exit 1
    fi

    if ! docker compose version > /dev/null 2>&1; then
        echo "Error: Docker Compose plugin is not available." >&2
        echo "Install the Docker Compose plugin so 'docker compose' works, then rerun ./scripts/quick_start.sh." >&2
        exit 1
    fi

    if ! docker info > /dev/null 2>&1; then
        echo "Error: Docker is installed but not usable by this user." >&2
        echo "Start Docker and confirm 'docker info' works without sudo, then rerun ./scripts/quick_start.sh." >&2
        if [[ "${OPK_PLATFORM_ID}" == rpi5* || "${OPK_PLATFORM_ID}" == "linux-x86_64" ]]; then
            echo "On Linux, this often means running: sudo usermod -aG docker \"\$USER\""
            echo "After that, log out and log back in."
        fi
        exit 1
    fi
}

container_running() {
    docker inspect -f '{{.State.Running}}' "${OPK_CONTAINER_NAME}" 2> /dev/null | grep -q '^true$'
}

container_ready() {
    docker exec "${OPK_CONTAINER_NAME}" \
        test -f "${CONTAINER_READY_FILE}" > /dev/null 2>&1
}

wait_for_container_ready() {
    local attempt

    for ((attempt = 0; attempt < 300; attempt++)); do
        if ! container_running; then
            echo "Error: quick-start container exited during startup: ${OPK_CONTAINER_NAME}" >&2
            docker logs "${OPK_CONTAINER_NAME}" >&2 || true
            return 1
        fi
        if container_ready; then
            return 0
        fi
        sleep 1
    done

    echo "Error: quick-start container did not become ready within 300 seconds: ${OPK_CONTAINER_NAME}" >&2
    echo "After saving files from the container writable layer, run ./scripts/quick-start/start-container.sh --recreate to replace it." >&2
    docker logs "${OPK_CONTAINER_NAME}" >&2 || true
    return 1
}

container_state_writable() {
    local ccache_dir path project_root
    project_root="$(docker exec -u dev "${OPK_CONTAINER_NAME}" \
        sh -c 'printf %s "${OPK_PROJECT_ROOT:-$PWD}"')"
    ccache_dir="$(docker exec -u dev "${OPK_CONTAINER_NAME}" \
        sh -c 'printf %s "${CCACHE_DIR:-${OPK_PROJECT_ROOT:-$PWD}/.cache/ccache}"')"
    if ! docker exec -u dev "${OPK_CONTAINER_NAME}" \
        mkdir -p "${ccache_dir}" "${project_root}/development/build"; then
        echo "Cannot create development cache directories as dev." >&2
        return 1
    fi
    for path in "${project_root}" "${ccache_dir}" "${project_root}/development/build"; do
        if ! docker exec -u dev "${OPK_CONTAINER_NAME}" test -w "${path}"; then
            echo "Not writable as dev: ${path}" >&2
            return 1
        fi
    done
    if docker exec -u dev "${OPK_CONTAINER_NAME}" test -e /home/dev/.bash_profile &&
        ! docker exec -u dev "${OPK_CONTAINER_NAME}" test -r /home/dev/.bash_profile; then
        echo "Not readable as dev: /home/dev/.bash_profile" >&2
        return 1
    fi
}

print_enter_hint() {
    echo "Container is running: ${OPK_CONTAINER_NAME}"
    echo "Enter it with:"
    echo "  ./scripts/enter_cli.sh"
    echo "       or"
    echo "  docker exec -it -u dev -e TERM=\"\$TERM\" ${OPK_CONTAINER_NAME} bash"
}

cd "${REPO_ROOT}"

HOST_UID="$(id -u)"
HOST_GID="$(id -g)"
export HOST_UID HOST_GID

require_docker

running_name="$(docker ps --filter "label=com.docker.compose.project=$project" \
    --filter "label=com.docker.compose.service=$OPK_CONTAINER_SERVICE" \
    --filter label=com.docker.compose.oneoff=False --format '{{.Names}}')"
turn_overrides="$(python3 scripts/private/workspace-network.py --export-turn-overrides "$project" "$COMPOSE_ENV_FILE")"
eval "$turn_overrides"
COMPOSE_COMMAND=(docker compose -p "$project")
if [[ -n "${OPK_COMPOSE_ENV_FILE:-}" ]]; then
    COMPOSE_COMMAND+=(--env-file "$OPK_COMPOSE_ENV_FILE")
elif [[ -f "$REPO_ROOT/.env" ]]; then
    COMPOSE_COMMAND+=(--env-file "$REPO_ROOT/.env")
fi
WEBRTC_HOST_IP="$(bash scripts/private/detect-webrtc-host-ip.sh)"
export WEBRTC_HOST_IP

if [[ "$running_name" == "$OPK_CONTAINER_NAME" && "$RECREATE" != true ]]; then
    # Older editor containers override the entrypoint that writes the ready marker.
    editor_folder="$(docker inspect -f '{{index .Config.Labels "devcontainer.local_folder"}}' "$OPK_CONTAINER_NAME")"
    if [[ -z "$editor_folder" ]]; then
        wait_for_container_ready
    fi
    endpoints="$(python3 scripts/private/workspace-network.py --running-endpoints "$project" "$OPK_CONTAINER_NAME")"
    if container_state_writable; then
        if [[ -n "$endpoints" ]]; then
            printf '%s\n' "$endpoints"
            print_enter_hint
            exit 0
        fi
        if [[ "$BUILD_POLICY" == always ]]; then
            BUILD_POLICY=if-missing
        fi
    fi

    echo "Refreshing the checkout container and its network settings."
    RECREATE="true"
fi

# Build before reserving a port slot so a cancelled build cannot strand a relay.
export OPK_BUILD_BASE_IMAGE="${OPK_BUILD_BASE_IMAGE:-$project-build-base}"
image="$("${COMPOSE_COMMAND[@]}" "${BUILD_FILES[@]}" config --images "${OPK_CONTAINER_SERVICE}")"
if [[ "$BUILD_POLICY" == never ]]; then
    docker image inspect "$image" > /dev/null
elif [[ "$BUILD_POLICY" == always ]] || ! docker image inspect "$image" > /dev/null 2>&1; then
    "${COMPOSE_COMMAND[@]}" "${BUILD_FILES[@]}" build opk-build-base "${OPK_CONTAINER_SERVICE}"
fi

echo
echo "Generating device overrides..."
bash .devcontainer/platform_init.sh \
    "${OPK_CONTAINER_SERVICE}" "${OPK_PICAMERA}" enabled

echo "Starting quick-start container:"
echo "  Platform: ${OPK_PLATFORM_NAME} (${OPK_PLATFORM_ID})"
echo "  Service:  ${OPK_CONTAINER_SERVICE}"
echo "  Name:     ${OPK_CONTAINER_NAME}"
echo
echo "Starting container..."
UP_ARGS=(up -d --no-deps --remove-orphans --no-build)
if [[ "$RECREATE" == "true" ]]; then
    UP_ARGS+=(--force-recreate)
fi
"${COMPOSE_COMMAND[@]}" "${COMPOSE_FILES[@]}" "${UP_ARGS[@]}" "${OPK_CONTAINER_SERVICE}"
wait_for_container_ready
if ! container_state_writable; then
    echo "Error: container development directories are not writable as dev." >&2
    exit 1
fi

echo
docker ps --filter "name=${OPK_CONTAINER_NAME}" --format 'table {{.Names}} {{.Status}}'

echo
print_enter_hint
