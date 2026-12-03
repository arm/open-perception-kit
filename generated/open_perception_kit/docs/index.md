---
title: Perception SDK
sidebar_position: 1
description: Read and exchange typed perception results in C++, Python, Rust, and TypeScript.
---
<!-- Generated from docs/public/sdk/index.md; edit the source and run ./scripts/perception-sdk.sh generate. -->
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

# Perception SDK

The Open Perception Kit SDK creates, decodes, and exchanges **typed perception
results** in C++, Python, Rust, and TypeScript. Use it to connect OPK inference
to application logic, inspect recorded output, or publish compatible results.
Decoding packets requires the SDK and its language runtime, not an OPK pipeline.

```text
OPK producer → FrameResults packet → SDK consumer → application
               ├─ source context
               ├─ detections / classifications / audio results
               └─ tracking / performance results
```

**FrameResults** is the result envelope. Each entry contains a typed payload;
each payload can contain multiple observations. A packet can contain repeated
payload types from different producers or successive audio windows. The SDK
handles serialization; the application chooses transport and presentation.

## Start here

1. Choose [C++](cpp.md), [Python](python.md), [Rust](rust.md), or
   [TypeScript](typescript.md). The language guides distinguish registry installation
   from the [SDK bundle](https://developer.arm.com/dev-docs/open-perception-kit/getting-started/binary-release).
2. Run the language's example to print a detection count. Python and TypeScript
   read a packaged sample; Rust can construct one directly. No camera, model, or
   inference runtime is needed. All readers also accept your own packet file.
3. Replace the example with your own [application output](https://developer.arm.com/dev-docs/open-perception-kit/how-to/use-output-in-app).
   Select the actual producer instance ID configured in your pipeline.
4. Apply the [result contracts](results.md) and [compatibility rules](compatibility.md).

For bundle commands, extract the ZIP under `share/opk/open-perception-kit/` and set
`SDK` to its absolute extracted directory, for example:

```bash
export SDK=/absolute/path/to/extracted-sdk
```

SDK versions are independent of OPK product versions. The bundle includes
`docs/example.packet`: a synthetic car detection from
`detector0`, in a 640 × 480 full-frame image. Its pixel rectangle is
`(10.5, 20.25, 30.75, 40.5)` in top-left/size form. It also contains an opaque
application payload, demonstrating that consumers need not understand every entry.
The examples count results; rendering requires the geometry checks in the reference.

When reading this repository, start with these Markdown pages under
`docs/public/sdk/`. Docusaurus renders the same pages for the website. The
[requirements reference](reference.md) is checked-in generated Markdown; package
copies under `generated/open_perception_kit/` are derived distribution artifacts.

## Choose the right interface

| Need | Interface |
| --- | --- |
| Read or write serialized packets | Language envelope API and generated payload types |
| Add results from an embedded Python postprocessor | `open_perception_kit.guest`; see [Python script Op](https://developer.arm.com/dev-docs/open-perception-kit/how-to/python-script-op) |
| Run models or control a pipeline | OPK runtime and GStreamer; separate from this SDK |
| Add a new shared result type | [Schema evolution workflow](https://github.com/arm/open-perception-kit/blob/main/schemas/perception/README.md) |

Use [requirements and payload inventory](reference.md) for this snapshot's exact
versions. Pre-generated packages do not require consumers to run FlatBuffers code
generation. The C++ SDK is header-only; Python, Rust, and TypeScript own their
decoded packet data. Python guest scripts instead access a live host envelope.

## Distribution and support

The ZIP contains language packages, matching Python/TypeScript runtimes, a Rust
vendor tree, schemas, and version-matched offline documentation. C++ FlatBuffers
headers are a separate prerequisite. See the language guides for registry and
offline installation options; Arm Artifactory access requires credentials.

The website describes its published snapshot. For an older or development
package, use the documentation shipped with that package. Package READMEs are
derived from these same guides. SDK code is Apache-2.0; `LICENSE` and `NOTICE`
accompany each language package, and bundled dependencies retain their notices.
Report problems through the [repository](https://github.com/arm/open-perception-kit/issues),
including SDK version, language, producer identity, and the decoding error.
