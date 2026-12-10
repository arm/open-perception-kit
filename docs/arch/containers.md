---
sidebar_position: 4
sidebar_label: Containers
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


# Container Structure

OPK uses separate container image lanes for development, documentation,
pre-commit checks, and deployment. The structure keeps tool-heavy images away
from runtime images while still giving each workflow a reproducible environment.

```plantuml
@startuml
!include ../plantuml/container-structure.puml
@enduml
```

## Architecture

The arrows below mirror the current Dockerfile `FROM` and artifact-copy
relationships.

```text
External bases
  debian:trixie-slim
  ghcr.io/astral-sh/uv (Trixie slim)

Shared base and artifact stages
  debian:trixie-slim
    -> opk-python-lock
    -> opk-demo-media
  ghcr.io/astral-sh/uv
    -> opk-python-tools
       -> opk-build-base
          -> opk-cross-build-base
       -> opk-models
       -> opk-release-sources

Development tooling lane
  opk-build-base
    -> opk-dev-base
       -> opk-dev-tools
          -> opk-dev
             -> opk-dev-macos-cache-build
             -> opk-dev-macos-ci
  opk-models
    --copy model artifacts--> opk-dev
  opk-demo-media
    --copy demo videos--> opk-dev

Documentation lane
  opk-python-tools
    -> opk-docs-prepare
       --copy PlantUML JAR--> opk-docs
  opk-dev-base
    -> opk-docs

Deployment lane
  opk-release-sources
    --copy sources without model artifacts--> deployment and Cairn stages
  opk-build-base
    -> opk-cross-build-base
    -> opk-deployment-build
  opk-demo-media
    --copy demo videos--> opk-deployment-build
  opk-deployment-build
    --copy selected /opt/opk-app, release archive, and ONNX Runtime outputs--> opk-deployment-base
  opk-gst-python
    --copy target CPython and GStreamer bindings--> opk-gstreamer-runtime-base
  debian:trixie-slim
    -> opk-gstreamer-runtime-base
       -> opk-python-ops-runtime
          -> opk-deployment-base
       -> opk-cairn-runtime

Helper lane
  debian:trixie-slim
    -> opk-pre-commit-runtime
```

To switch Python minors, update `python.version`, `python.patch`, and every
CPython-specific wheel in
[`development/ops-python/runtime.json`](../../development/ops-python/runtime.json).
Select matching NumPy and tokenizer `regex` wheels for both `x86_64` and
`aarch64`. Record each wheel's filename, URL, and SHA-256 hash. If a new
package release is needed, update its version too. The `py3-none-any` wheels
for `ftfy` and `wcwidth` can be reused.
When the selected minor matches Trixie, the containers use Debian's interpreter
and patch updates for that minor. For another minor, uv installs the locked
upstream release. The development and runtime images build their GI/GStreamer
bindings for the selected interpreter.

Native LXC setup uses Debian's Python and GI bindings. If the lock selects
another minor, setup stops before replacing the devtools venv. Use the
`opk-dev` Docker image to develop with that minor.

APT packages follow the selected Debian or Raspberry Pi distribution without
exact revision pins, allowing security updates and architecture-specific package
rebuilds to resolve together. Python and native library ABI selections, SDK
artifact locks, and shared validation tools retain their compatibility constraints;
the Dockerfiles explain those constraints beside the retained versions.

The main `Dockerfile` owns the cross-lane stage graph where tool stages inherit
from `opk-build-base`, `opk-cross-build-base`, or `opk-dev-base`. The same file
also contains narrow artifact stages for model downloads and demo media so
development and deployment can consume the same resolved inputs without
inheriting artifact-stage tools. The helper runtime uses a separate top-level
Dockerfile because it does not share the core Debian build graph.

Native Meson, Valgrind, and clang-tidy workflows use the shared
`.github/actions/setup-build` action. Quick-start smoke uses `opk-dev`.
Host pre-commit hooks build `Dockerfile.pre-commit` directly and use Trixie's system Python
when the OPK runtime selects a different minor.

Binary release jobs build `opk-deployment-base` locally and export its validated
architecture archives. Users extract the matching architecture package and set
its plugin directory in `GST_PLUGIN_PATH`.

## Runtime Contracts

The image graph describes what each image contains. The runtime environment is
completed by Compose service selection and host-generated overrides, which are
part of the container contract as well.

### Device Passthrough

Before a development or quick-start container is created,
`.devcontainer/platform_init.sh` runs on the Docker host and calls
`scripts/private/dev-init.sh`. The initialization flow discovers cameras, audio
devices, shared memory, and DMA-related resources, then generates
the matching `.devcontainer/docker-compose.<kind>.*.yaml` overrides and
`devices.env` entries.

The selected Compose service, generated overrides, and `devices.env` together
define which host resources enter the container. Device discovery must stay on
the host because the container cannot discover resources that have not yet been
passed through.

### Host And Bridge Networking

Linux and remote Raspberry Pi development normally inherit host networking from
`compose.base.yaml`, so services such as the OPK web UI and documentation server
bind directly on the Docker host. WSL and macOS enable the checked-in TURN
override: the OPK and coturn services use bridge networking, required ports are
published, and WebRTC traffic can use the advertised host address and relay
port range. CI and narrow helper services also use bridge networking because
they do not need the development runtime's direct host service exposure.

See [WebRTC and TURN](../public/how-to/webrtc-turn.md) for relay requirements
and manual setup.

Build networking is a separate setting from runtime `network_mode`; changing
one does not change the other.

Opening a VS Code devcontainer stops other OPK development containers and their
TURN sidecars before building. Checkout-specific container names do not isolate
host ports, so only one OPK development checkout can remain running through this
startup flow. This also stops containers left running after their VS Code window
closed and can disconnect another active OPK development session. Cleanup uses
Compose service and configuration-file labels, preserves the current checkout's
containers even with a project-name override, and leaves rich-console stacks,
unrelated containers, images, and volumes intact. Stop a rich-console stack before
opening a devcontainer that needs the same ports. Quick-start and console
initialization do not request this cleanup.

### Browser Media Output

Direct display and audio forwarding from a container varies across Linux,
remote hosts, WSL, and macOS. Runtime presets therefore normally terminate in
`opksink`, which encodes the media and exposes browser playback and control over
WebRTC and HTTP. This keeps the normal headless and remote workflow independent
of host display forwarding and avoids a separate UDP media-output contract.

See [opksink](elements/opksink.md) for the element's media, signaling, control,
and lifecycle details. Its current application-boundary limitations are tracked
in [Known Limitations](known-limitations.md).

## Motivation

Development and CI containers need broad tooling: compilers, build systems,
formatters, test tools, coverage tools, and diagnostics. Deployment containers
need the opposite: a smaller runtime environment with only the packages and OPK
outputs required to run the application.

Keeping these concerns separate avoids turning the normal development image into
a hidden release artifact and avoids shipping compilers, source trees, temporary
build directories, or quality-check tooling in deployment images.

The intended contract is:

- Tool images provide repeatable environments for building, checking, and
generating artifacts from the current checkout.
- Artifact stages resolve shared inputs such as model files and demo media once,
then copy them into the images that need them.
- Deployment build stages compile and package OPK during image creation.
- Deployment runtime images copy only selected runtime outputs from deployment
build stages.
- Helper images stay narrow and support one workflow, such as pre-commit checks.

## Installed Tools By Layer

ONNX Runtime defaults to Microsoft's NuGet package while the GitHub assets are
unavailable. Set `OPK_ONNXRUNTIME_SOURCE=github` for native installation and release
validation, or pass `--build-arg OPK_ONNXRUNTIME_SOURCE=github` to Docker, to use the
original GitHub archives. Both sources have separate pinned checksums.

The lists below name the tools or runtime packages added by each layer. Child
stages inherit everything from their parent unless noted otherwise.

- `opk-build-base`: `ca-certificates`, `curl`, `git`, `build-essential`,
  `ninja-build`, `pkg-config`, `cmake`, `unzip`, and the selected Python with
  matching development headers and shared library. It installs pinned Meson
  and the common requirements for release validation in the shared devtools venv.
  It also provides OpenSSL, fmt, FFTW, libsoup, JSON-GLib, and GStreamer
  development headers.
- `opk-cross-build-base`: currently inherits `opk-build-base` and gives the
  deployment build lane a named cross-build root.
- `opk-demo-media`: starts from `debian:trixie-slim`, adds `ca-certificates`,
  `curl`, and `bash`, then runs `scripts/private/download-demo-videos.sh` unless
  `NO_EXAMPLE_CONTENT=true`. The optional `huggingface_token` build secret is
  exposed as `HF_TOKEN` only to this download step. Without a nonempty token,
  the downloader skips downloads and leaves an empty directory on a fresh build.
  The stage consumes `HF_DOWNLOAD_CACHEBUST` so adding a token to a subsequent
  quick start does not reuse a cached anonymous skip; authenticated direct Docker
  builds must also supply a fresh value for that argument.
  The checked-in manifest locks each file from the Arm Multimedia Hugging Face
  bucket by SHA-256, and a completed download emits `data/videos/SHA256SUMS`
  beside the verified media. `--check` remains strict even without a token.
- `opk-models`: creates a venv with the selected CPython and installs the model
  downloader dependencies from `requirements/models.txt`, then runs
  `scripts/download-models.py` with the optional Hugging Face build secret to
  resolve model artifacts under `config/models`.
- `opk-release-sources`: copies the build context through
  `scripts/private/copy-without-models.py`, excluding descriptor-referenced
  model files and partial downloads. Deployment and Cairn stages consume this
  output; the stage has no download dependencies.
- `opk-dev-base`: adds `wget`, `sudo`, `gnupg`, `shfmt`, `zip`, `python3-gi`,
  `pre-commit`, `lldb-17`, `ccache`, `file`, GStreamer runtime plugins,
  `actionlint`, ONNX Runtime, `uv`, the `opk-ci` tool, and `plumber`.
  It installs the dependencies from `requirements/models.txt` in the devtools
  venv alongside its GI/GStreamer bindings. It owns
  the shared mounted-checkout entrypoint used by development and CI targets.
- `opk-dev-tools`: adds ExecuTorch packages, locale support, shell/editor tools
  such as `zsh`, Vim, Neovim, Nano, tmux, bash completion, `mc`, debugging and
  language tools such as `gdb` and `clangd`, browser and device tools such as
  Firefox ESR and `v4l-utils`, search/navigation tools such as `ripgrep`,
  `fd-find`, `eza`, and `bat`, Lua/LuaRocks/tree-sitter support, network
  diagnostics such as `iproute2`, `ping`, `traceroute`, `arping`, DNS tools,
  `tcpdump`, and `nmap`, plus VS Code C++ tools and Oh My Zsh setup.
- `opk-dev`: adds optional Raspberry Pi camera packages when `OPK_PICAMERA` is
  enabled, ensures an ARM64 ONNX Runtime path is available, and copies resolved
  model artifacts and demo videos into `/opt/opk-app` for first-run seeding. It
  does not copy the repository or prebuilt OPK binaries into the image.
- `opk-docs-prepare`: prepares public Markdown and diagrams using Python, Java,
  Graphviz, fonts, and the pinned PlantUML JAR, without development tooling.
- `opk-docs`: adds the shared Arm renderer, pnpm, Java, Graphviz, fonts,
  and Doxygen to the development base, copying the JAR from `opk-docs-prepare`.
- `opk-deployment-build`: inherits `opk-cross-build-base`, adds the target
  sysroot when cross-building, installs target ONNX Runtime, downloads Meson
  subprojects, copies model configurations from the checkout and demo
  videos from `opk-demo-media`, builds OPK release outputs, and collects
  `/opt/opk-app`. Native release builds install the ExecuTorch toolchain and
  enable the Python operation module for the runnable deployment image. They use
  the selected repository commit and local content hashes of the normal tracked
  `tools/flowdata-sdk` sources to verify and package the checked-in open-perception-kit
  snapshot without Git metadata. Generator sources are copied beside
  `tools/perception` and updated manually, not fetched during the build.
  Release builds reuse the same Meson build to create
  the validated architecture tarball in `/opt/opk-release-artifacts`. The native
  archive contains the Python operation module and its type stub under
  `share/opk/python`. Python runtime packages are installed in a host environment
  outside the archive. Cross builds omit the embedded Python
  operation module because its target Python development dependency cannot be
  discovered through the current cross file.
- `opk-python-ops-runtime`: uses the selected Python and its matching shared library
  on the target platform. The embedded Python venv contains the pinned
  target-architecture NumPy wheel, the pinned FlatBuffers wheel, and the
  generated Open Perception Kit Python package.
- `opk-cairn-runtime`: installs the selected Python and its GI and GStreamer
  bindings for the Cairn integration.
- `opk-deployment-base`: contains only the selected deployment outputs and
  runtime dependencies: OpenSSL, fmt, FFTW, libsoup, JSON-GLib,
  libusb, zlib, GStreamer runtime/tools/plugins, optional Raspberry Pi camera
  packages, ONNX Runtime libraries, the target-platform Python operation
  runtime, the OPK app, and any release tarball copied from
  `opk-deployment-build`.
- `opk-pre-commit-runtime`: starts from `debian:trixie-slim` and adds
  `ca-certificates`, `curl`, `git`, `shfmt`, `actionlint`, and `opk-ci`.

Quick-start builds mount a compiler cache at `$OPK_PROJECT_ROOT/.cache/ccache`.
On macOS, the Compose override selects `opk-dev-macos-ci` and mounts project-scoped
compiler cache and build output volumes. The container entrypoint maps the host
UID/GID and seeds the compiler cache from `/opt/opk-ccache`, which is populated
by `opk-dev-macos-cache-build`.

## Image Lanes

The development lane starts from shared native build tooling and adds the normal
interactive development environment. The final `opk-dev` image is for working in
a mounted checkout. It may carry resolved model artifacts for first-run setup,
but it should contain tools and dependency libraries, not a prebuilt copy of OPK
from the repository.

CI jobs build and test the checked-out source at job runtime. There is no
separate general-purpose CI image. The `opk-ci` Python tool remains installed
in the development and pre-commit images.

The `opk-docs` image reuses the development base and adds documentation
generation tools. Publication source preparation uses the independent
`opk-docs-prepare` image. For release documentation
publishing, see [Publish From GitHub Actions](../README.md#publish-from-github-actions).

The deployment lane combines build and runtime roles with shared artifact inputs.
`opk-deployment-build` inherits the cross-build base, copies model configurations
and demo media, compiles OPK, and collects `/opt/opk-app`. For a native release
it also packages the checked-in Open Perception Kit snapshot and creates the
architecture archive. `opk-python-ops-runtime` creates the Python environment
on the target platform. `opk-deployment-base` is the runnable deployment image
that receives the application and archive from the builder and the Python
environment from the target runtime stage.

The helper lane contains `opk-pre-commit-runtime`, which runs local repository
checks from the host Git hook.

## Use Cases

Use the development images for interactive work, local builds, debugging, and
running the kit from a mounted checkout.

Use the development container for local tests and `opk-ci` commands.
See the [CI workflow definitions](../../.github/workflows/) for the standalone CI checks.

Use the documentation image for explicit local generation of public and
architecture pages, PlantUML diagrams, and optional Doxygen output.

Use the deployment build and runtime images when producing a runnable deployment
image. This lane combines model configurations, demo media, compiled OPK
outputs, and runtime libraries. Users supply downloaded model files through a
runtime mount. It is the only lane where OPK binaries should be
built into an image as part of the image creation process.

Use helper images for narrow automation that does not need the full development
or CI environment. The pre-commit runtime is one example: the host hook invokes a
small container that runs repository checks against the mounted checkout.
