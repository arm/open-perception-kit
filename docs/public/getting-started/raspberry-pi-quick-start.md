---
title: Raspberry Pi 5 Tutorial
sidebar_position: 1
sidebar_label: Raspberry Pi 5
description: Run Open Perception Kit on a Raspberry Pi 5 target with VS Code, Dev Containers, and the browser viewer.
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


# Raspberry Pi 5 Tutorial

Use this tutorial when OPK will run on a Raspberry Pi 5. Your normal computer is used to connect with VS Code. The build, container, and pipeline run on the Raspberry Pi.

This page follows the intended first-user path:

1. Check the hardware.
2. Flash Raspberry Pi OS and enable SSH.
3. Connect to the Pi.
4. Install Pi prerequisites.
5. Clone OPK on the Pi.
6. Open OPK from VS Code.
7. Prepare the Dev Container.
8. Build and run the first pipeline.
9. See first inference in the browser.
10. Try a camera source after first success.

## 1. Check The Hardware

You need:

- Raspberry Pi 5.
- Raspberry Pi OS based on Debian Trixie.
- Around 15 GB of free disk space on the Pi for OPK.
- Network connection between your normal computer and the Raspberry Pi.
- Power supply suitable for Raspberry Pi 5 and attached hardware.
- Optional camera. The first run uses checked-in sample media, so the camera is not required for first success.

The Raspberry Pi quick-start path requires Linux and the `apt-get` package
manager. A Pi running Windows cannot use this path.

## 2. Flash Raspberry Pi OS And Enable SSH

The best way to enable SSH is during imaging. That lets you control the Pi from your normal computer without connecting a monitor and keyboard.

Follow [Raspberry Pi SSH Setup](raspberry-pi-ssh.md) before you continue if SSH is not already working.

Expected result: this command works from your normal computer in the **host shell**:

```bash
ssh <username>@raspberrypi.local
```

If `raspberrypi.local` does not work, use the Raspberry Pi IP address:

```bash
ssh <username>@<raspberry-pi-ip-address>
```

## 3. Connect To The Raspberry Pi

Run on your normal computer in the **host shell**:

```bash
ssh <username>@raspberrypi.local
```

After login, you are in the **Raspberry Pi shell**. The next commands run on the Pi.

## 4. Update The Pi And Install Packages

Run in the **Raspberry Pi shell**:

```bash
sudo apt update
sudo apt full-upgrade -y
sudo rpi-eeprom-update -a
```

Follow the link below to install Docker: 

* [Debian Installation Guide](https://docs.docker.com/engine/install/debian/)

Install Docker Engine and the Docker Compose and Buildx plugins from the Debian guide. Buildx is required for OPK's BuildKit image builds.

If the upgrade asks for a reboot, reconnect with SSH afterwards.

## 5. Run A Preflight Check

Run in the **Raspberry Pi shell**:

```bash
docker info
docker --version
docker compose version
docker buildx version
```

If `docker info` fails with a permission error, add your user to the `docker` group and log out and back in:

```bash
sudo usermod -aG docker "$USER"
```

Expected result: Docker Engine, Docker Compose, and Docker Buildx print version information.

If these checks fail, fix them before opening the project in VS Code. The Dev Container depends on the Pi host setup.

## 6. Clone OPK On The Raspberry Pi

Run in the **Raspberry Pi shell**:

The `latest_release` tag points to the latest successfully completed release.
The detached HEAD message is expected when checking out a release tag.

```bash
git clone --branch latest_release https://github.com/arm/open-perception-kit.git
cd open-perception-kit
```

HTTPS cloning is the simplest first path. If you must clone with SSH, use [GitHub SSH Key Setup](github-ssh-key.md).
After your SSH key is configured in git you can clone the repository:

```bash
git clone --branch latest_release git@github.com:arm/open-perception-kit.git
```

Expected result: the `opk` folder exists on the Raspberry Pi.

The standard OPK models download without a Hugging Face account or token.
For your own private or gated models, see
[Bring your model](../how-to/bring-your-model.md).

## 7. Check VS Code Prerequisites On Your Computer

On your normal computer, install:

- Visual Studio Code.
- VS Code **Remote - SSH** extension.
- VS Code **Dev Containers** extension.

These extensions are required before you connect to the Pi with VS Code.

## 8. Open The Pi From VS Code

On your normal computer, open VS Code.

1. Open the Command Palette.
   - Windows/Linux: `Ctrl+Shift+P`.
   - macOS: `Cmd+Shift+P`.
2. Run **Remote-SSH: Connect to Host...**.

![VS Code Remote SSH open remote window command](../assets/16-open-remote-window.png)

3. Choose or enter:

```text
<username>@raspberrypi.local
```

If `.local` did not work in the terminal, use the IP address instead:

```text
<username>@<raspberry-pi-ip-address>
```

![VS Code SSH host selection](../assets/18-select-ssh-configuration.png)

Expected result: VS Code opens a remote window connected to the Raspberry Pi.

## 9. Open The OPK Folder And Prepare The Container

In the VS Code remote window:

1. Open the `opk` folder on the Raspberry Pi.

![VS Code opening the OPK folder on the Raspberry Pi](../assets/19-reopen-folder.png)

2. Open the Command Palette.
3. Run **Dev Containers: Reopen in Container**.

![VS Code reopening the Raspberry Pi project in a Dev Container](../assets/20-reopen-in-container.png)

4. Choose **Raspberry Pi 5 open-perception-kit**.

VS Code may say that it is building the container. Think of this as preparing the OPK environment. It can take several minutes on the first run.

Expected result: VS Code reloads and opens the repository inside the Dev Container. A new VS Code terminal is now the **Docker shell on the Raspberry Pi**.

## 10. Build The Project

Run in the **Docker shell on the Raspberry Pi**:

```bash
./scripts/build.sh debug false
```

You can also use the VS Code task:

1. Open the Command Palette.
2. Run **Tasks: Run Task**.
3. Choose **00 Build Project**.

![VS Code build task for OPK](../assets/08-build-project.png)

Expected result: the build finishes without errors and `tools/opk-menu` exists.

## 11. Run The First Pipeline

A pipeline is a saved runtime preset. It tells OPK where the input comes from, which models can run, and where the result is shown.

Run in the **Docker shell on the Raspberry Pi**:

```bash
./tools/opk-menu full-onnx-raspicam
```

For a USB camera exposed as `/dev/video0`, run `./tools/opk-menu full-onnx-usb-cam` instead. Use `./tools/opk-menu yolo26n-320` when you want the video-file source.

> We are working on providing access to a set of demo videos. Until they are
> available, please [use your own input videos](../how-to/media-input.md#use-a-video-file).

Leave this terminal open. The pipeline is running while this command is active.

Expected result: OPK starts the selected ONNX pipeline.

![OPK pipeline selection view](../assets/09-select-pipeline.png)

## 12. Open The Web UI

Open the **OPK browser** URL printed at startup on your normal computer.
Replace `localhost` with `raspberrypi.local` or the Pi's IP address and keep
the published port. Run `./scripts/quick_start.sh` again in the same folder
on the Pi to display the current URL.

In the **Model Selector** panel, enable a model to start inference.

![OPK browser UI after opening the web view](../assets/10-browser-ui.png)

Expected result: the page shows the OPK view and enabling a model produces an overlay or result. If you chose `full-onnx-raspicam` or `full-onnx-usb-cam`, the browser shows live camera input.

## 13. Switch From Sample Media To Camera

The checked-in camera presets use live camera sources by default:

- `full-onnx-raspicam` uses the Raspberry Pi camera source.
- `full-onnx-usb-cam` uses the USB camera source at `/dev/video0`.

For the full camera walkthrough, use [Use A Camera](../how-to/camera-input.md).

Use the manual source-editing path below only when your camera device, camera name, resolution, or pipeline preset needs to differ from those defaults.

Open the pipeline file you want to adapt and replace the first source lines in the `pipeline` array.

The checked-in sample source currently starts like this:

```json
"filesrc location=\"${OPK_PROJECT_ROOT:-/work}/data/videos/GettyImages-1140581459.mov\" !",
"decodebin !",
"videoconvert !",
"video/x-raw,format=BGRA !",
```

For a USB camera, check the device path in the **Raspberry Pi shell**:

```bash
v4l2-ctl --list-devices
```

If the camera is `/dev/video0`, replace the source lines with:

```json
"v4l2src device=/dev/video0 ! \"image/jpeg,width=1280,height=720,framerate=30/1\" !",
"jpegdec !",
"videoconvert ! video/x-raw,format=BGRA !",
```

For a CSI camera, check the camera name in the **Raspberry Pi shell**:

```bash
rpicam-hello --list-cameras
```

Then use the full camera name in a source block like this:

```json
"libcamerasrc camera-name=\"/base/axi/pcie@1000120000/rp1/i2c@80000/imx708@1a\" !",
"video/x-raw,format=RGB,width=1536,height=864,framerate=60/1 !",
"videoconvert ! video/x-raw,format=BGRA !",
```

Keep the rest of the pipeline unchanged for the first camera test.

The pipeline files also contain these alternative camera sources as templates:

- `alternative-source-usbcam` for USB cameras.
- `alternative-source-raspicam` for Raspberry Pi CSI cameras.

Expected result: after you rerun `opk-menu`, the browser shows camera input.

## 14. Stop And Run Again

To stop OPK, click the terminal that is running the pipeline and press `Ctrl+C`.

To run the last selected pipeline again, run in the **Docker shell on the Raspberry Pi**:

```bash
./tools/opk-menu -l
```

## If Something Fails

- If terminal SSH fails, return to [Raspberry Pi SSH Setup](raspberry-pi-ssh.md).
- If VS Code cannot connect over SSH, confirm terminal SSH works first.
- If `raspberrypi.local` does not resolve, use the Pi IP address.
- If the Dev Container does not start, confirm Docker works on the Raspberry Pi with `docker info`.
- If the browser opens but no result appears, enable a model in the **Model Selector** panel.
- If you expected a live camera feed, use `full-onnx-raspicam` for a Raspberry Pi camera or `full-onnx-usb-cam` for a USB camera at `/dev/video0`, then follow the camera section above if your device needs custom source settings.

[Back to Get Started](/getting-started)
