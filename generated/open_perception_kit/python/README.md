<!-- Generated from docs/public/sdk/python.md; edit the source and run ./scripts/perception-sdk.sh generate. -->
<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
SPDX-License-Identifier: Apache-2.0

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at https://www.apache.org/licenses/LICENSE-2.0
Unless required by applicable law or agreed to in writing, software distributed
under the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
CONDITIONS OF ANY KIND, either express or implied. See the License for the
specific language governing permissions and limitations under the License.
-->

# Python SDK

> SDK 1.5.0. The authoritative, version-matched reference and example packet
> are included in `open_perception_kit/docs`, accessible with `importlib.resources.files('open_perception_kit').joinpath('docs')`.
> Website links below describe the current published documentation and may differ from this package.

Use `open_perception_kit.packet` to read and write serialized FrameResults.
See [requirements](https://developer.arm.com/dev-docs/open-perception-kit/sdk/reference#requirements) for the Python version, FlatBuffers
dependency range, and runtime supplied in this snapshot.

## Install

Create a virtual environment. With `SDK` pointing to the [extracted bundle](https://developer.arm.com/dev-docs/open-perception-kit/sdk/):

```bash
python3 -m venv .venv
. .venv/bin/activate
python -m pip install --no-index --find-links "$SDK/python" \
  -r "$SDK/python/requirements.txt"
```

For Arm-authenticated stable releases, declare a named uv index instead:

```toml
[project]
dependencies = ["open_perception_kit==<released-sdk-version>"]

[[tool.uv.index]]
name = "edge-ai-tooling"
url = "https://artifactory.arm.com/artifactory/api/pypi/edge-ai-tooling.pypi/simple"
explicit = true
authenticate = "always"

[tool.uv.sources]
open_perception_kit = { index = "edge-ai-tooling" }
```

Authenticate with `uv auth login artifactory.arm.com`, then run `uv lock` and
`uv sync --locked`. Development snapshots are supplied through their release-job
artifact URLs or the bundle, not the stable index. Pin the package version and
retain the consumer lockfile.

## Read a packet

Save as `read_results.py`. After either installation method, run
`python read_results.py` to read the example included in the installed package.
Expected output: `1 detection(s)`.
For your own data, run `python read_results.py /path/to/results.packet producer-id`.

```python
import argparse
from importlib.resources import files
from pathlib import Path

from open_perception_kit.packet import decode, ProducerIdentityStatus
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT

parser = argparse.ArgumentParser(description="Read a producer's box detections")
parser.add_argument("packet", nargs="?", help="raw packet; defaults to the packaged example")
parser.add_argument("producer", nargs="?", default="detector0")
args = parser.parse_args()
data = (Path(args.packet).read_bytes() if args.packet else
        files("open_perception_kit").joinpath("docs/example.packet").read_bytes())
env = decode(data)
if not env.valid():
    raise ValueError(env.error())
if env.producer_identity() not in (
    ProducerIdentityStatus.EXACT_MATCH,
    ProducerIdentityStatus.COMPATIBLE_MATCH,
):
    raise ValueError("incompatible packet producer")

matches = []
for boxes in env.for_each(BoxDetectionsT):
    producer = boxes.layer.producer if boxes.layer else None
    identity = producer.instanceId if producer else None
    if isinstance(identity, bytes):
        identity = identity.decode("utf-8")
    if identity == args.producer:
        matches.append(boxes)
if not matches:
    raise ValueError("selected producer unavailable or undecodable")
count = sum(len(boxes.detections or []) for boxes in matches)
print(f"{count} detection(s)")
```

## Work with results

| Operation | API |
| --- | --- |
| Iterate every payload of a type | `env.for_each(BoxDetectionsT)` |
| Count payloads, not detections | `env.count(BoxDetectionsT)` |
| Get an occurrence, or `None` | `env.get(BoxDetectionsT, index)` |
| Publish a generated native object | `out = Envelope(); out.add(boxes); packet = out.serialize()` |
| Attach application-owned bytes | `out.add(external_key("com.example.data"), data)` |

Import `Envelope` and `external_key` from `open_perception_kit.packet` for writing.
Generated native classes end in `T`; their fields use camelCase, for example
`instanceId`. Decoded strings may be `bytes`, and absent vectors may be `None`.
`None` is distinct from valid category ID `0`, score `0.0`, or decision `False`.
NumPy array accessors require the optional `numpy` extra; packet decoding does not.

Packet access returns unpacked values. Editing a returned object does not update
the existing entry: add it to a new envelope to publish the edited result.
Typed iteration omits unknown and undecodable entries; successful outer decoding
does not establish semantic validity. Follow [result contracts](https://developer.arm.com/dev-docs/open-perception-kit/sdk/results) and
[forwarding rules](https://developer.arm.com/dev-docs/open-perception-kit/sdk/compatibility#forwarding-and-editing).

## Python guest scripts

`open_perception_kit.guest` is a separate live-envelope API. It intentionally
raises an import error outside a host that registers `open_perception_kit_bridge`.
Existing guest payloads are read-only; scripts append new results. Guest strings
are Python `str`, unlike some packet-native strings. The wheel includes `guest.pyi`
and `py.typed` for editor support. See [Python script Op](https://developer.arm.com/dev-docs/open-perception-kit/how-to/python-script-op)
for the supported host environment and tensor lifetimes.
