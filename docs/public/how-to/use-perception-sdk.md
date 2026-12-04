---
title: Use the Perception SDK bundle
sidebar_label: Perception SDK bundle
description: Choose a language SDK and read typed perception results from an OPK bundle.
---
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

# Use the Perception SDK bundle

The SDK reads and writes typed FrameResults packets in C++, Python, Rust, and
TypeScript. Start with the [SDK overview](../sdk/index.md), then choose a language.

Download an [OPK binary release](../getting-started/binary-release.md) and extract
its nested ZIP under `share/opk/open-perception-kit/`. The SDK version is independent
of the product version. The extracted bundle contains:

| Path | Contents |
| --- | --- |
| `docs/` | Version-matched guides, requirements, payload inventory, and example packet |
| `cpp/` | Header-only SDK, CMake/Meson integrations, optional Python bridge |
| `python/` | SDK and FlatBuffers wheels, offline requirements |
| `rust/` | Crate, Cargo lockfile, and vendored dependencies |
| `typescript/` | SDK and FlatBuffers npm tarballs |
| `schemas/`, `metadata/` | Source schemas, descriptor, and generation receipt |

## Install the Python SDK

Follow the [Python guide](../sdk/python.md) for a virtual environment, offline or
Arm-authenticated installation, packet decoding, and the separate guest interface.

## Install the TypeScript SDK

Follow the [TypeScript guide](../sdk/typescript.md) for exact tarball installation,
payload subpath imports, and a runnable ES module example.

## Integrate the Rust SDK

Follow the [Rust guide](../sdk/rust.md) for registry or vendored installation,
consumer lockfiles, and typed selection.

## Integrate the C++ SDK

Follow the [C++ guide](../sdk/cpp.md) for exact FlatBuffers prerequisites,
CMake/Meson integration, and a complete packet reader.

## Verify provenance

The archive's `open-perception-kit-release-manifest.json` records its contents,
hashes, and SDK requirements. The adjacent `.zip.provenance.json` records the
repository commit, dirty state, and archive/descriptor/receipt hashes. The
`.zip.sha256` sidecar records the archive checksum.

With the matching release tooling available in a checkout:

```bash
./scripts/perception-sdk.sh verify \
  /path/to/open-perception-kit-<sdk-version>.zip --require-sidecars
```

Keep both sidecars beside the ZIP. The bundle includes `LICENSE`, `NOTICE`, and
`LICENSING.md`; individual packages retain their own notices.

## Build the bundle

Maintainers should use [SDK maintenance](../../arch/sdk-maintenance.md) for source
generation, documentation ownership, drift checks, and reproducible packaging.
Applications consume the pre-generated packages.
