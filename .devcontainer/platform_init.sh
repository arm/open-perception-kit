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

# This runs on the *host* (before the container is created).
# Generate docker-compose override(s) for camera/device passthrough.

TARGET_SERVICE_KIND="${1:-opk-dev}"
OPK_PICAMERA="${2:-disabled}"
OPK_WEBRTC_TURN="${3:-disabled}"
TARGET_CONTAINER_KIND="${4:-devcont}"

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
cd "$ROOT_DIR"

case "${OPK_PICAMERA}" in
    enabled | disabled) ;;
    *)
        echo "Error: OPK_PICAMERA must be 'enabled' or 'disabled'." >&2
        exit 2
        ;;
esac

case "${OPK_WEBRTC_TURN}" in
    enabled | disabled) ;;
    *)
        echo "Error: OPK_WEBRTC_TURN must be 'enabled' or 'disabled'." >&2
        exit 2
        ;;
esac

if [[ ! "${TARGET_CONTAINER_KIND}" =~ ^[a-zA-Z0-9_-]+$ ]]; then
    echo "Error: container kind contains unsupported characters." >&2
    exit 2
fi

# CLI and VS Code write the same checkout files. Bash holds the lock until this script exits.
# This lock is needed to avoid race condition between concurrent CLI and VSCode starts from
# the same workspace.
mkdir -p .cache/ccache "${OPK_CCACHE_PATH:-.cache/ccache}"
exec 9>> .cache/platform-init.lock
python3 -c 'import fcntl, sys; fcntl.flock(sys.stdin, fcntl.LOCK_EX)' <&9

upsert_env_value() {
    local file="$1"
    local key="$2"
    local value="$3"

    touch "$file"
    if grep -q "^${key}=" "$file"; then
        sed -i.bak "s|^${key}=.*|${key}=${value}|" "$file"
        rm -f "${file}.bak"
    else
        printf "%s=%s\n" "$key" "$value" >> "$file"
    fi
}

remove_env_value() {
    local file="$1"
    local key="$2"

    [[ -f "$file" ]] || return
    sed -i.bak "/^${key}=/d" "$file"
    rm -f "${file}.bak"
}

source scripts/private/workspace-name.sh
if [[ "${TARGET_CONTAINER_KIND}" == rich ]]; then
    project_prefix=opk-rich
else
    project_prefix=opk-dev
fi
workspace_project="$(get_compose_project_name "$project_prefix")"
OPK_BUILD_BASE_IMAGE="${OPK_BUILD_BASE_IMAGE:-${workspace_project}-build-base}"
workspace_container="$(get_container_name "$TARGET_CONTAINER_KIND")"
printf 'name: %s\nservices:\n  %s:\n    container_name: %s\n' \
    "$workspace_project" "$TARGET_SERVICE_KIND" "$workspace_container" > \
    ".devcontainer/docker-compose.${TARGET_CONTAINER_KIND}.workspace.yaml"
if [[ "$TARGET_CONTAINER_KIND" == devcont ]]; then
    platform_override=.devcontainer/docker-compose.devcont.platform.yaml
    if [[ "$(uname -s)" == Darwin ]]; then
        cp .devcontainer/docker-compose.devcont.macos-cache.yaml "$platform_override"
        for env_file in .env .devcontainer/.env; do
            upsert_env_value "$env_file" HOST_UID "$(id -u)"
            upsert_env_value "$env_file" HOST_GID "$(id -g)"
        done
    elif [[ -n "${XDG_RUNTIME_DIR:-}" && -d "$XDG_RUNTIME_DIR" ]]; then
        cp .devcontainer/docker-compose.devcont.wayland.yaml "$platform_override"
    else
        printf 'services: {}\n' > "$platform_override"
    fi
fi
if [[ "$TARGET_SERVICE_KIND" == opk-dev && "${5:-}" == vscode && "${OPK_WEBRTC_TURN}" == enabled ]]; then
    # VS Code invokes Compose again outside this script, where its project override takes precedence.
    editor_project="$(docker compose -f ".devcontainer/docker-compose.${TARGET_CONTAINER_KIND}.workspace.yaml" config --no-consistency --format json |
        python3 -c 'import json, sys; print(json.load(sys.stdin)["name"])')"
    if [[ "$editor_project" != "$workspace_project" ]]; then
        echo "Unset COMPOSE_PROJECT_NAME to open this checkout as $workspace_project (resolved $editor_project)." >&2
        exit 1
    fi
fi
if [[ "$OPK_WEBRTC_TURN" == enabled ]]; then
    turn_overrides="$(python3 scripts/private/workspace-network.py --export-turn-overrides "$workspace_project" "${OPK_COMPOSE_ENV_FILE:-}")"
    eval "$turn_overrides"
fi

chmod +x scripts/private/dev-init.sh || true
touch devices.env
bash ./scripts/private/dev-init.sh \
    "${TARGET_SERVICE_KIND}" "${TARGET_CONTAINER_KIND}" devices.env

upsert_env_value .env OPK_PICAMERA "$OPK_PICAMERA"
upsert_env_value .devcontainer/.env OPK_PICAMERA "$OPK_PICAMERA"
upsert_env_value devices.env OPK_PICAMERA "$OPK_PICAMERA"
upsert_env_value .env OPK_BUILD_BASE_IMAGE "$OPK_BUILD_BASE_IMAGE"
upsert_env_value .devcontainer/.env OPK_BUILD_BASE_IMAGE "$OPK_BUILD_BASE_IMAGE"
# Compose build secrets require the source variable to exist. Keep only an empty
# interpolation fallback on disk; an exported host HF_TOKEN overrides it.
upsert_env_value .env HF_TOKEN ""
upsert_env_value .devcontainer/.env HF_TOKEN ""
HF_DOWNLOAD_CACHEBUST="${HF_DOWNLOAD_CACHEBUST:-$(scripts/private/generate-hf-download-cachebust.sh)}"
upsert_env_value .env HF_DOWNLOAD_CACHEBUST "$HF_DOWNLOAD_CACHEBUST"
upsert_env_value .devcontainer/.env HF_DOWNLOAD_CACHEBUST "$HF_DOWNLOAD_CACHEBUST"

if [[ "${OPK_WEBRTC_TURN}" = enabled ]]; then
    chmod +x scripts/private/detect-webrtc-host-ip.sh || true
    WEBRTC_HOST_IP="${WEBRTC_HOST_IP:-"$(./scripts/private/detect-webrtc-host-ip.sh)"}"
    export WEBRTC_HOST_IP
    if [[ "${TARGET_SERVICE_KIND}" == opk-dev && "${TARGET_CONTAINER_KIND}" == devcont && "${5:-}" == vscode ]]; then
        # VS Code can reuse running containers or start stopped ones without recreating them.
        workspace_containers="$(docker ps --all --filter "label=com.docker.compose.project=${workspace_project}" \
            --filter label=com.docker.compose.oneoff=False \
            --format '{{.ID}} {{.Label "com.docker.compose.service"}} {{.Label "com.docker.compose.project.config_files"}}')"
        restart_ids=()
        dev_container=""
        while read -r container_id service config_files; do
            [[ -n "${container_id}" ]] || continue
            case "${service}" in
                opk-dev | coturn) ;;
                *) continue ;;
            esac
            case ",${config_files}," in
                *"/.devcontainer/docker-compose.rich.yaml,"*) continue ;;
                *"/.devcontainer/compose.devcont.yaml,"* | ",-,") ;;
                *) continue ;;
            esac
            project_directory="$(docker inspect --format '{{index .Config.Labels "com.docker.compose.project.working_dir"}}' "${container_id}")"
            if [[ ! "${project_directory}" -ef "${ROOT_DIR}/.devcontainer" && ! "${project_directory}" -ef "${ROOT_DIR}" ]]; then
                continue
            fi
            if [[ "${service}" == opk-dev ]]; then
                dev_container="${container_id}"
            fi
            restart_policy="$(docker inspect --format '{{.HostConfig.RestartPolicy.Name}}' "${container_id}")"
            if [[ "${restart_policy}" != no ]]; then
                restart_ids+=("${container_id}")
            fi
        done <<< "${workspace_containers}"

        if [[ "${#restart_ids[@]}" -gt 0 ]]; then
            docker update --restart=no "${restart_ids[@]}" > /dev/null
        fi
    fi
    relay_name="$(get_container_name "$TARGET_CONTAINER_KIND" turn)"
    python3 scripts/private/workspace-network.py "$workspace_project" "$TARGET_SERVICE_KIND" \
        "$TARGET_CONTAINER_KIND" "$relay_name" "${dev_container:-}"
else
    printf 'services:\n  %s: {}\n' "$TARGET_SERVICE_KIND" > ".devcontainer/docker-compose.${TARGET_CONTAINER_KIND}.network.yaml"
    for env_file in .env .devcontainer/.env devices.env; do
        remove_env_value "$env_file" WEBRTC_HOST_IP
        remove_env_value "$env_file" OPK_WEBRTC_TURN_MIN_PORT
        remove_env_value "$env_file" OPK_WEBRTC_TURN_MAX_PORT
    done
fi
