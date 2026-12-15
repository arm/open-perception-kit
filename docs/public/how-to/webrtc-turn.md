---
title: WebRTC and TURN
sidebar_position: 3
sidebar_label: WebRTC and TURN
description: When TURN is needed, how to enable it, and how to troubleshoot missing video.
---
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

# WebRTC and TURN

TURN relays video when NAT, container networking, or a firewall blocks a direct
WebRTC connection between OPK and the browser. The web page can load even when
the video connection fails.

## Development containers

Quick-start, VS Code, and rich-console give each repository folder its own Docker
Compose project and TURN relay. You can switch branches in a folder and reconnect
to the same running container. In `docker ps`, a checkout named `opk-dev-2`
appears as `opk-opk-dev-2-<hash>` and its relay as `opk-opk-dev-2-turn-<hash>`.
The eight hexadecimal characters come from the checkout’s physical path, so
folders with the same name in different locations can run side by side. The
rich console uses the prefix `opk-rich-`. Each relay has its own IP address on
Docker's default bridge. Its development container shares that address. Other
containers on the bridge can reach services by container IP.

Run these commands from a host shell in the checkout.

```bash
./scripts/quick_start.sh                 # Start or redisplay the browser URLs
./scripts/enter_cli.sh                   # Enter this folder's development shell
./scripts/quick-start/cleanup-container.sh  # Remove this folder's quick-start containers
```

### Manage containers

Run `./scripts/container-manager.py` to group OPK containers by checkout. A TURN
relay can appear under two checkouts. Cleaning one keeps the relay while another
container depends on it. Use `--list` to see folders, container names and states,
including stopped containers and relays left behind by an interrupted launch.

Use Up/Down to move and Space to mark folders, or choose **All OPK workspaces**.
On the same screen, press **1** for containers only (the default) or **2** for
containers and images. Press Enter to preview the cleanup. With no folders
marked, Enter previews the highlighted folder. In the preview, press Enter to
remove the listed items or Esc to return to your selection.

In the text menu, enter group numbers. For example, `1 3 +images` previews
containers and images for groups 1 and 3.

The menu recognizes older OPK containers by their Compose service, launch image
or OPK runtime environment. A container with no checkout appears under its own
name. If an image-ID launch can be identified only by a current image alias,
it appears under **Possible OPK containers** and requires explicit selection.

**Unknown/orphaned TURN containers** lists each `coturn/coturn` container without
a matching OPK container. These may belong to other applications. Select one
explicitly to clean it up. Even then, cleanup keeps a relay if another container
shares its network namespace. **All OPK workspaces** skips both unverified groups.

Choose **containers and images** on the first pass if you want both. Once the
last container for a checkout is gone, its group disappears from the menu.
Image cleanup includes the selected containers' launch references. It includes
the default build-base tag only if the image's build labels identify the
project and its `opk-build-base` service, and no OPK main container remains in
that project. Images used by other containers are kept.
If a container was launched by image ID or digest, its local tags are preserved.
If a remaining container mounts an image by a mutable tag, Docker exposes only
the original tag. Cleanup then keeps the images and removes the selected containers.
Cleanup removes a tag using its approved manifest digest. Docker's classic
image store keeps mutable tags because it cannot remove them by tag and digest
together. The separate host-wide reset includes unrelated projects. Check the
Docker context or `DOCKER_HOST` in the heading before confirming with Enter.
It can point to a remote daemon.
All three actions preserve named volumes and checkout files.

### Port selection

When starting without a running relay, the checkout tries slots 1 through 10 in
order. Docker binds all of a slot's ports together. Other containers or host
services can make a slot unavailable. Reconnecting to a running relay preserves
its slot. Quick-start and VS Code share the same slot in a folder. The rich
console uses a separate slot.

| Host service | Slot 1 | Slot 2 | Slot 3 |
| --- | --- | --- | --- |
| Web UI (HTTP) | 9099 | 9199 | 9299 |
| SSH (with the devcontainer SSH server) | 2022 | 2122 | 2222 |
| Generated docs (host loopback) | 3003 | 3103 | 3203 |
| Plain HTML docs | 8080 | 8180 | 8280 |
| WebRTC signaling | 8000 | 8100 | 8200 |
| Controls | 8001 | 8101 | 8201 |
| Metadata WebSocket | 8002 | 8102 | 8202 |
| Microphone signaling | 8003 | 8103 | 8203 |
| Runtime logs (container port 8005) | 18005 | 18105 | 18205 |
| Metadata TCP (host loopback) | 7001 | 7101 | 7201 |
| TURN listener (TCP and UDP) | 3478 | 3578 | 3678 |
| TURN relay (UDP, inclusive) | 49000–49050 | 49100–49150 | 49200–49250 |

Each slot adds 100 to the host ports, including both ends of the TURN relay
range. For a browser on another computer, replace `localhost` in the printed
Web UI URL with the Docker host's LAN address. In the development shell,
`env | grep '^OPK_PUBLISHED_PORT_'` lists the TCP mappings.

Automatic collision avoidance covers the first ten slots. More than ten
environments can run on a host. To select a specific slot, set `OPK_PORT_SLOT`
on the host at launch:

```bash
OPK_PORT_SLOT=21 ./scripts/quick_start.sh
```

Docker tries an explicitly selected slot once and reports any
conflict. Higher slots can overlap earlier services. For example, slot 11's
metadata TCP port is 8001, also used by slot 1 for controls.

Startup prints the TURN listener and relay range. To override the relay range,
export `OPK_WEBRTC_TURN_MIN_PORT` and `OPK_WEBRTC_TURN_MAX_PORT` before
startup. Both values are absolute port numbers. Set `WEBRTC_HOST_IP`
if automatic detection picks an address the browser cannot reach.

The relay listens on the host's network interfaces. Its bundled credentials
(`test` / `test123`) are for a trusted LAN. Set `OPK_WEBRTC_TURN_USERNAME`
and `OPK_WEBRTC_TURN_CREDENTIAL` before launch to use your own credentials.

Quick-start also accepts these settings in a dotenv file. For example, run
`./scripts/quick-start/start-container.sh --env-file ./turn.env`. Exported
shell values take precedence. When you run `./scripts/enter_cli.sh` later,
the CLI and VS Code reuse the selected file for TURN settings. Cleanup clears
the selection. The generated network override contains the effective TURN
credentials and is readable only by its owner.

Cleanup, an explicit rebuild, or a network change that requires quick-start or
VS Code to replace the pair removes files stored in the container writable layers.
Keep work in the mounted checkout or a named volume. If a first VS Code or rich
build fails or is cancelled after allocation, its relay holds the ports for a
retry. To release them, run `./scripts/quick-start/cleanup-container.sh` for
VS Code or `./scripts/private/run-console.sh down` for the rich console.

For a custom listener such as `opksink ws-port=9000`, add
`- "127.0.0.1:9000:9000"` under the relay's `ports` in
`.devcontainer/docker-compose.devcont.turn.yaml.in` and restart quick-start.
Docker publishes this example on host loopback. Choose a free host port for
each checkout and bind the service to an interface reachable from Docker.

Use the same folder for `scripts/private/run-console.sh up`,
`scripts/private/enter-console.sh`, and `scripts/private/run-console.sh down`
when working in the rich console.

### Migrating an older checkout

Older initializers wrote `OPK_WEBRTC_TURN_MIN_PORT=49000` and
`OPK_WEBRTC_TURN_MAX_PORT=49050` to the checkout's `.env`. Automatic allocation ignores
that generated pair. To use those exact bounds, export them or select the file
explicitly with `--env-file`. Use distinct ranges for concurrent checkouts.

Before the first checkout-scoped launch, identify any old containers and their
project with `docker compose ls -a`. Save files from their writable layers.
From the old checkout/revision, run its quick-start cleanup or
`./scripts/private/run-console.sh down` for the rich console. Compose retains
named volumes. To find the old rich-console data before removing its container,
run `docker inspect opk-dev-rich --format '{{json .Mounts}}'`. For named
volumes, copy the contents of the old configs and work-tree volumes to host
directories, then set `OPK_RICH_CONFIGS_MOUNT` and `OPK_RICH_WORK_TREE_MOUNT`
to those absolute paths. Existing bind mounts can reuse their original paths.

The deployment image and native pipelines can use an existing TURN service.
Set `OPK_WEBRTC_TURN_SERVER` to its authenticated TURN URL in the pipeline's
environment before launching OPK. OPK supplies the ICE settings to the browser.

## Missing or black video

`Connected` means the browser has received video frames. If the picture is black,
check the source video and pipeline output.

| Browser message | What to check |
| --- | --- |
| `Connection failed. Try TURN.` | No TURN server is configured. Enable a relay using the steps above. |
| `Connection failed. Check network/TURN.` | Check that the relay is running and its IP, credentials, and firewall ports are correct. |
| `Waiting for video…` or `No video. Retrying…` | Check that the pipeline is running and its input produces frames. Check the browser and pipeline logs if video still does not arrive. |
| `Signaling unavailable. Check server.` | Check that OPK is running and the signaling server is reachable. |
| `Playback failed. Check browser.` | Check browser playback permissions and the browser console. |

The browser allows an ICE disconnect ten seconds to recover before restarting
the connection. An ICE failure still triggers an immediate restart. The separate
video-frame watchdog remains active during this grace period. Missing video alone
does not mean TURN is required.
