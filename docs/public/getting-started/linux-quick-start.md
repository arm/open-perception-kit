---
title: Linux Quick Start
sidebar_position: 3
sidebar_label: Linux
description: Set up Open Perception Kit on Linux with Docker Engine and a local VS Code Dev Container.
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


# Linux Quick Start

Use this guide on a Linux computer. OPK runs inside a VS Code Dev Container, so build and run commands happen inside the container after setup.

## What You Need

Install these before you start:

- Git.
- Docker Engine.
- Docker Compose.
- Docker Buildx (required for BuildKit image builds).
- Around 23 GB of free disk space for OPK on x86_64.
- Visual Studio Code.
- VS Code **Dev Containers** extension.
- `v4l-utils`, optional for the first run but useful for camera work.

Install Docker Engine and the Compose and Buildx plugins using the instructions for your
distribution in the **host shell**:

- [Docker Engine installation](https://docs.docker.com/engine/install/)

Install Git and optionally `v4l-utils`
On Debian or Ubuntu:

```bash
sudo apt-get update
sudo apt-get install -y git v4l-utils
```

Install VS Code from your normal package source if it is not already installed.

Check Docker in the **host shell**:

```bash
docker --version
docker compose version
docker buildx version
docker info
```

If `docker info` fails with a permission error, add your user to the `docker` group and log out and back in:

```bash
sudo usermod -aG docker "$USER"
```

## 1. Get The Repository

The easiest path is HTTPS cloning. It does not require an SSH key.

Run in the **host shell**:

The `latest_release` tag points to the latest successfully completed release.
The detached HEAD message is expected when checking out a release tag.

```bash
git clone --branch latest_release https://github.com/arm/open-perception-kit.git
cd open-perception-kit
```

If you must clone with SSH, set up your key first: [GitHub SSH Key Setup](github-ssh-key.md).

Expected result: you are in the `opk` folder.

## 2. Open The Project In VS Code

Run in the **host shell**, from the `opk` folder:

```bash
code .
```

The standard OPK models download without a Hugging Face account or token.
For your own private or gated models, see
[Bring your model](../how-to/bring-your-model.md).

In VS Code:

![VS Code opened in the OPK repository](../assets/04-starting-point-vscode.png)

1. Open the Command Palette with `Ctrl+Shift+P`.
2. Run **Dev Containers: Reopen in Container**.

![VS Code command palette showing Reopen in Container](../assets/05-reopen-in-container.png)

3. Choose **PC open-perception-kit**.

![VS Code Dev Container selection dialog](../assets/06-reopen-in-container2.png)

4. Wait for the container to finish building.

Expected result: VS Code reloads into the Dev Container.

![VS Code terminal inside the Dev Container](../assets/07-in-container-new-console.png)

## 3. Build OPK

Open a new terminal in VS Code after the container is ready. This terminal is the **Docker shell**.

Run in the **Docker shell**:

```bash
./scripts/build.sh debug false
```

You can also use the VS Code task **00 Build Project**.

![VS Code build task for OPK](../assets/08-build-project.png)

Expected result: the build finishes without errors and `tools/opk-menu` exists.

## 4. Start The First Pipeline

> We are working on providing access to a set of demo videos. Until they are
> available, please [use your own input videos](../how-to/media-input.md#use-a-video-file).

Run in the **Docker shell**:

```bash
./tools/opk-menu yolo26n-320
```

You can also use the VS Code task **00 Run project and select pipeline** and choose `yolo26n-320`.
On Linux with a USB camera exposed as `/dev/video0`, choose `full-onnx-usb-cam` for a live camera source enabled by default.

![OPK pipeline selection view](../assets/09-select-pipeline.png)

Expected result: the pipeline starts and keeps running in the terminal. Leave that terminal open.

## 5. Open The Web UI

Open the **OPK browser** URL printed at startup in Microsoft Edge or Firefox.
Run `./scripts/quick_start.sh` again in the same host folder to display its current URL.

In the **Model Selector** panel, enable a model to start inference.

![OPK browser UI after opening the web view](../assets/10-browser-ui.png)

Expected result: the page shows the OPK view and enabling a model produces an overlay or result. The default quick-start pipeline uses checked-in sample media; `full-onnx-usb-cam` uses a USB camera at `/dev/video0`.

## 6. Stop And Run Again

To stop OPK, click the terminal that is running the pipeline and press `Ctrl+C`.

To run the last selected pipeline again, run in the **Docker shell**:

```bash
./tools/opk-menu -l
```

## If Something Fails

- If Buildx is missing, follow the [Buildx installation instructions](https://github.com/docker/buildx#installing).
  Debian/Ubuntu distribution packages call it `docker-buildx`; Docker's package
  repository calls it `docker-buildx-plugin`. On other distributions, use the
  matching package or upstream installation method for your architecture.
  Confirm `docker buildx version` works before rerunning quick-start. The classic
  builder cannot build OPK images and can report an empty `BUILDPLATFORM` error.
- If the container cannot start, check that `docker info` works in the host shell.
- If the build command is not found, confirm that you are in the Docker shell and in `/work`.
- If the browser opens but no result appears, enable a model in the **Model Selector** panel.
- If you see a path error, confirm that VS Code opened the repository folder, not its parent folder.

[Back to Get Started](/getting-started)
