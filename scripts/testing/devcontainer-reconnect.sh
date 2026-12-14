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

# Run on the Docker host with Dev Containers CLI and a loaded SSH agent.
# The supplied test checkout must be unused. Both test containers are removed.
set -euo pipefail

cd "${1:?Usage: devcontainer-reconnect.sh TEST_CHECKOUT [pc|rpi5]}"
profile=".devcontainer/${2:-pc}/devcontainer.json"
source scripts/private/workspace-name.sh
project="$(get_compose_project_name opk-dev)"
existing="$(docker ps -aq --filter "label=com.docker.compose.project=$project")"
if [[ -n "$existing" ]]; then
    echo "The test needs an unused checkout: $PWD" >&2
    exit 1
fi

agent_keys="$(ssh-add -L)"
key_dir="$(mktemp -d)"
trap 'rm -rf "$key_dir"' EXIT
ssh-keygen -q -t ed25519 -N '' -f "$key_dir/test-key"

cli() { ./scripts/quick-start/start-container.sh; }
editor() { devcontainer up --workspace-folder "$PWD" --config "$PWD/$profile" --skip-post-create; }
dev_id() {
    docker ps -q --no-trunc --filter "label=com.docker.compose.project=$project" \
        --filter label=com.docker.compose.service=opk-dev --filter label=com.docker.compose.oneoff=False
}

check_ssh() {
    local container="$1" port expected actual
    local vars=(LD_LIBRARY_PATH GST_PLUGIN_PATH WEBRTC_HOST_IP OPK_PUBLISHED_PORT_8000 OPK_WEBRTC_TURN_PORT)
    port="$(docker exec "$container" printenv OPK_PUBLISHED_PORT_2222)"
    expected="$(docker exec "$container" printenv "${vars[@]}")"
    actual="$(ssh -n -o BatchMode=yes -o IdentitiesOnly=yes -o ConnectionAttempts=10 \
        -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$key_dir/$container-known-hosts" \
        -i "$key_dir/test-key" -p "$port" dev@localhost printenv "${vars[@]}")"
    [[ "$actual" == "$expected" ]]
}

check_handoff() (
    trap './scripts/quick-start/cleanup-container.sh' EXIT
    "$1"
    local container
    container="$(dev_id)"
    docker exec -i -u dev "$container" sh -ec 'umask 077; mkdir -p ~/.ssh; cat >> ~/.ssh/authorized_keys' < "$key_dir/test-key.pub"
    # Editor-first startup can return while the entrypoint is still copying models.
    docker exec "$container" timeout 300 sh -c 'until ssh-keyscan -T 1 -t ed25519 -p 2222 localhost >/dev/null 2>&1; do sleep 1; done'
    check_ssh "$container"
    "$2"
    [[ "$(dev_id)" == "$container" ]]
    [[ "$(docker exec -u dev "$container" ssh-add -L)" == "$agent_keys" ]]
    check_ssh "$container"
    ./scripts/quick-start/cleanup-container.sh
    trap - EXIT
    local networks
    networks="$(docker network ls -q --filter "label=com.docker.compose.project=$project")"
    [[ -z "$networks" ]]
)

check_handoff cli editor
check_handoff editor cli
