---
title: Use an OPK Binary Release
sidebar_position: 3
sidebar_label: Binary Release
description: Install and integrate an OPK architecture package without an OPK-specific loader wrapper.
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


# Use an OPK binary release

Each release contains these archives:

- `opk-<version>-linux-x86_64.tar.gz`
- `opk-<version>-linux-aarch64.tar.gz`

Choose the architecture archive that matches `uname -m`. The release also provides
runtime/demo Debian packages and SBOMs. Documentation is published as a site;
see the [release artifact inventory](../../arch/release-process.md#builds-and-artifacts).

The same native builds can be downloaded from the commandline as well:

```bash
gh auth login
gh release download v<version> --repo arm/open-perception-kit --pattern 'opk-<version>-linux-<architecture>.tar.gz'
```

Verify the hash shown beside the archive on the GitHub Release or Artifactory
workflow summary before extracting it:

```bash
sha256sum opk-<version>-linux-<architecture>.tar.gz
```

Architecture packages contain the OPK plugins, the private
`lib/opk/opk-runtime.so` and common libraries, model descriptors and
OpChains, `opksink` web assets, approved notices, and ONNX Runtime. They also
contain the experimental ExecuTorch and PythonScript operation modules, plus
the SDK and descriptor schemas:

- `share/opk/open-perception-kit/` contains the open-perception-kit ZIP, checksum, and
  provenance sidecar;
- `share/opk/schemas/json/` contains all descriptor JSON Schema versions
  copied from the released source, including Model v2 and OpChain v3.

The descriptor schemas are direct OPK package content, separate from the SDK
ZIP. The archive includes the detection filter helper `opk_detection_filter.py`, the PythonScript type stub and generated Python SDK
`pyproject.toml` and `requirements.txt` under `share/opk/python`;
PythonScript's Python packages are installed in a host environment.

They deliberately exclude model binaries, `opk-menu`, pipeline presets, examples, sample
media, documentation, source, tests, debug files, public C++ headers,
unused ONNX provider libraries, and accelerator drivers or firmware.
ExecuTorch SDK headers and static libraries
are build inputs and are not exposed by the archive.

## Host prerequisites

OPK packages target Debian Trixie. Install the system GStreamer runtime and
tools with the Base, Good, and Bad plugin sets, including Nice and the WebRTC
plugins. GLib (minimum 2.72), OpenSSL, zlib, Brotli, zstd, libsoup 3, json-glib, the
C/C++ runtimes, and any required accelerator driver and firmware remain host
dependencies. The Arm package also requires the system `libusb-1.0` runtime.
PythonScript OpChains and Python detection filters require the Python minor specified in
`development/ops-python/runtime.json` at the release revision and its matching
shared library. Provide venv support and GI/GStreamer bindings for that
interpreter. Debian's `python3-venv` and `python3-gst-1.0` packages supply these
for the distribution's default minor. For another installation, set
`OPK_PYTHON` to the absolute path of the interpreter with those bindings.
From the release's source checkout, run:

```bash
minor="$(/usr/bin/python3 -c 'import json; print(json.load(open("development/ops-python/runtime.json"))["python"]["version"])')"
python="${OPK_PYTHON:-/usr/bin/python$minor}"
export OPK_PYTHON_RUNTIME_VENV="$PWD/.venv-python-ops-$minor"
"$python" -m venv --system-site-packages "$OPK_PYTHON_RUNTIME_VENV"
"$OPK_PYTHON_RUNTIME_VENV/bin/python" -c 'import gi; gi.require_version("Gst", "1.0"); from gi.repository import Gst; Gst.init(None)'
./scripts/setup-python-ops-runtime.sh --python "$python" \
  --venv "$OPK_PYTHON_RUNTIME_VENV" \
  --perception-sdk generated/open_perception_kit/python
```

The setup script reuses this environment and installs the versions recorded in
the runtime and SDK descriptors. For manual installation, use
`requirements/python-ops.txt`, also included in the archive as
`share/opk/python/requirements.txt`:

```bash
"$OPK_PYTHON_RUNTIME_VENV/bin/python" -m pip install -r requirements/python-ops.txt
```

Install the Open Perception Kit SDK wheel separately from the bundled SDK ZIP.
The virtual environment stays outside the extracted archive. Launch Python
applications with its interpreter so both PyGObject and the PythonScript
dependencies are available:

```bash
"$OPK_PYTHON_RUNTIME_VENV/bin/python" your_app.py
```

`OPK_PYTHON_RUNTIME_VENV` selects the interpreter for native hosts such as
`gst-launch-1.0`. It cannot switch an already running Python interpreter.

## Extract and discover the plugins

Extract the archive anywhere readable, then set only `GST_PLUGIN_PATH`:

```bash
tar -xzf opk-<version>-linux-<architecture>.tar.gz
export OPK_PACKAGE_ROOT="$PWD/opk-<version>-linux-<architecture>"
export GST_PLUGIN_PATH="$OPK_PACKAGE_ROOT/lib/gstreamer-1.0"
gst-inspect-1.0 opkinfer
```

Do not set an OPK-specific `LD_LIBRARY_PATH`. Each plugin and private runtime
library uses a package-relative RUNPATH.

`opk-runtime.so` is a private dependency of the packaged plugins, not a public
C++ SDK. Cairn integrates the package through standard GStreamer APIs and does
not compile against OPK headers.

The package has one ONNX Runtime binary, `libonnxruntime.so.<version>`.
The version is pinned in `requirements/build.json` and recorded in the
binary's adjacent `.provenance.json` file.
`libonnxruntime.so.1` is only a symbolic link to that file, not a second
runtime. The link is required because the runtime's upstream SONAME is recorded
as `DT_NEEDED=libonnxruntime.so.1` in the shared `libopk-onnx.so` backend; the dynamic loader
looks up that exact name.

For source and licence review, the archive keeps third-party notices under
`share/opk/licenses/`, including the NumPy header licence for PythonScript.
The ONNX Runtime library also has an adjacent
`.provenance.json` recording its download and file hashes. ExecuTorch source
identity is included with its notices when provided by the build input.

ExecuTorch is statically linked into `lib/opk/opk-executorch-ops.so`. It remains
experimental and does not add a public SDK surface to the binary release.

The plugin directory contains these supported plugins:

- `libopkcomm.so`
- `libopkinfer.so`
- `libopkosd.so`
- `libopkperformance.so`
- `libopkprompt.so`
- `libopksink.so`
- `libopksrc.so`
- `libopktracker.so`

## Integrate a Cairn GStreamer backend

Cairn uses its existing GStreamer API to construct pipelines containing OPK
elements. Point `GST_PLUGIN_PATH` at the extracted plugin directory before
initializing GStreamer; the plugins locate `opk-runtime.so` and the other
private libraries through their package-relative RUNPATHs.

The package exposes no OPK C++ headers and Cairn does not link directly to
`opk-runtime.so`. The `opkperformance` element remains available as a normal
GStreamer element, but the OPK C++ performance-metrics API is not part of the
binary release.

To consume serialized `FrameResults`, Cairn can verify and extract the nested
Open Perception Kit SDK with the matching release tooling:

```bash
sdk_root="$OPK_PACKAGE_ROOT/share/opk/open-perception-kit"
./scripts/perception-sdk.sh verify \
  "$sdk_root/open-perception-kit-<sdk-version>.zip" \
  --require-sidecars
unzip "$sdk_root/open-perception-kit-<sdk-version>.zip" -d open-perception-kit
```

Use the C++, Python, Rust, or TypeScript package from that extracted SDK. The SDK
version is independent of the product version: OPK 0.1.4 includes SDK 1.0.0.

For continuing MobileSAM box prompts, see the
[public GStreamer prompt protocol](../how-to/box-prompts.md). It describes
command events, acknowledgements and session-aware results, plus the remaining
Cairn backend bridge needed to expose them to remote clients.

## Download models

The architecture tarballs contain model descriptors and OpChains, with pinned
`hfDownload` metadata, but no model binaries. For those tarballs, download the
models before running inference. The `opk-demo` Debian package already includes
its model binaries and does not need this download step.
The standard OPK model sources are public and support anonymous downloads.
Private or gated repositories require a read-only `HF_TOKEN` with access to those models.

The existing quick-start setup downloads models into the checkout's
`config/models` directory. Use a checkout at the release's source revision and
run `./scripts/quick_start.sh`. Set `HF_TOKEN` in your host shell only when your
models require authentication. The local development image seeds downloaded
files into the checkout at startup.

For an extracted binary package, reuse the same downloader to populate the
package's model directory. Put the extracted package under the checkout's
`var/` directory so it is accessible in the quick-start container, then run
from the host shell, retaining `HF_TOKEN` if authentication is required:

```bash
eval "$(./scripts/quick-start/detect-environment.sh --shell)"
docker exec -u dev -e HF_TOKEN "$OPK_CONTAINER_NAME" \
  python3 /work/scripts/download-models.py \
  --models-dir /work/var/opk-<version>-linux-<architecture>/share/opk/models
```

Downloads are checked against the descriptor's SHA-256. Failed or inaccessible
downloads are reported and skipped; check the output before starting inference.
Inference then uses the local files and needs no Hugging Face token.

| Package | Backend | Descriptor directories |
| --- | --- | --- |
| x86_64 and Arm | ONNX | `mobilegaze-mobilenet-v2`, `nitec-resnet-18`, `ultraface-rfb-320`, and the `yolo26{n,s}-{320,480,640}` variants |
| x86_64 and Arm | ExecuTorch | `mobilegaze-mobilenet-v2-executorch`, `nitec-resnet-18-executorch` |

Deployment and Cairn images also contain no model binaries. The top-level
`compose.yaml` mounts the checkout's `config/models` into the deployment
container. Download the models through quick start first. When creating a
container directly, mount the downloaded model directories at
`/work/config/models`; Cairn needs `yolo26n-320`.

## Run packaged inference

After downloading the models, descriptors, binaries, and compatible OpChains
are under `share/opk`. For example:

```python
import os
from pathlib import Path

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst

package_root = Path(os.environ["OPK_PACKAGE_ROOT"])
os.environ["GST_PLUGIN_PATH"] = str(package_root / "lib/gstreamer-1.0")
Gst.init(None)

pipeline = Gst.parse_launch(
    "videotestsrc num-buffers=30 ! videoconvert ! "
    "video/x-raw,format=BGRA ! opkinfer name=infer ! fakesink"
)
pipeline.get_by_name("infer").set_property(
    "opchain-path", str(package_root / "share/opk/models/yolo26n-320/opchain.json")
)
pipeline.set_state(Gst.State.PLAYING)
message = pipeline.get_bus().timed_pop_filtered(
    Gst.CLOCK_TIME_NONE, Gst.MessageType.ERROR | Gst.MessageType.EOS
)
pipeline.set_state(Gst.State.NULL)
if message.type == Gst.MessageType.ERROR:
    raise RuntimeError(message.parse_error()[0].message)
```

`opksink` serves the packaged browser UI from `web/content` by default. Its
`static-files` property remains available when an application needs an explicit
web root. Each pipeline supports one `opksink`, including nested bins.

The browser's Add/Replace picker discovers installed models under
`$OPK_PROJECT_ROOT/config/models`. For an extracted package, create a workspace
that exposes the downloaded package models at that path before starting the pipeline:

```bash
export OPK_PROJECT_ROOT="$PWD/opk-workspace"
mkdir -p "$OPK_PROJECT_ROOT/config"
ln -s "$OPK_PACKAGE_ROOT/share/opk/models" "$OPK_PROJECT_ROOT/config/models"
```

Only model-local `opchain.json` files with installed model binaries appear.
See [browser model editing](../how-to/configure-elements.md#edit-models-from-the-browser)
for Stop/Edit/Save behavior and editing limits. Top-level `opk-menu` pipeline
presets and sample media are intentionally not part of the binary release.

The manual Release workflow builds and smoke-tests both native architecture
archives before publication. It runs from `main` after the release-preparation
PR merges; merging or pushing to `main` does not publish product packages.
See the [release process](../../arch/release-process.md) for publication
destinations, artifact checks and the protected approval gate.

[Back to Getting Started](/getting-started)
