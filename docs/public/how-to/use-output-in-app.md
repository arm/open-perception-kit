---
title: Feed inference into an application
sidebar_position: 6
sidebar_label: App output
description: Obtain a FrameResults packet and decode it with a language SDK.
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

# Feed inference into an application

OPK exports **FrameResults packets**, containing typed observations from inference,
tracking, and performance elements. Decode these with the [Perception SDK](../sdk/index.md).
The SDK handles packet data; your application owns transport and lifecycle.

## Obtain a packet

| Source | How to use it |
| --- | --- |
| SDK example | Use `docs/example.packet` from an extracted SDK bundle to test your reader without inference. |
| In-process GStreamer application | Place `opkcomm name=results method=none` before appsink and call its [`serialize-results` action](../../arch/elements/opkcomm.md#pulling-a-frame-and-its-results) with the sample's `GstBuffer`. An `ok` response contains raw packet bytes; distinguish `no-metadata` from `error`. |
| One-image inference | Follow [opchain-exec](https://github.com/arm/open-perception-kit/blob/main/development/examples/opchain-exec/README.md#run), adding `--packet-out` to save the raw binary result. |
| Pipeline file/stdout output | Configure [opkcomm](../../arch/elements/opkcomm.md). Decode the base64 `frame_results_packet_b64` field when its encoding is `perception-frame-results+base64`. |

Pass the **decoded binary bytes**, not the JSON wrapper or base64 text, to the SDK.
For example, in Python, `base64.b64decode(record["frame_results_packet_b64"], validate=True)`
extracts the packet from a parsed record after checking its encoding marker.

The JSON marker is `frame_results_encoding`. The direct action returns a
`GstStructure` owning a `GBytes` reference; retain the bytes before releasing the
structure (`g_bytes_ref()` in C++, `.ref()` in Python). Keep the sample separately
while accessing its image memory. The [action contract](../../arch/elements/opkcomm.md#pulling-a-frame-and-its-results)
includes the status handling and Python example.

## Read and select results

1. Follow the [C++](../sdk/cpp.md), [Python](../sdk/python.md),
   [Rust](../sdk/rust.md), or [TypeScript](../sdk/typescript.md) quick start.
2. Check decoding and [producer SDK compatibility](../sdk/compatibility.md).
3. Select a payload type and the configured `LayerInfo.producer.instance_id`.
   Iterate all matches; do not select by display label or packet order.
4. Validate [result semantics](../sdk/results.md) before using coordinates,
   category IDs, track identities, or audio-window timing.

A successful empty collection is different from an absent result. Keep invalid
or unsupported data distinguishable from a negative decision. Apply retention,
deduplication, and reset policies explicitly; windowed audio assessments may outlive
the video packet that carried them, while stale image detections should expire.

## Transport boundary

The current runtime has no standard versioned application endpoint for all
perception results. `opksink`'s control/WebRTC stack is a demo integration surface;
SDK compatibility does not promise control-protocol stability. Use the direct
action for in-process consumers or the file/packet path for recorded output.
For remote consumers, choose a transport with explicit message framing,
limits, reconnect handling, and source-reset behavior for your application.
