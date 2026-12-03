---
title: SDK requirements and payloads
sidebar_position: 8
description: Version-matched package requirements and the generated payload inventory.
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

# SDK requirements and payloads

This reference is generated from the SDK descriptor, language integrations, and
verified generation receipts. It describes SDK **1.2.0**, independently
of the OPK product version. Use the copy shipped with your package when versions differ.

## Requirements

| Language | Package version | Requirement | FlatBuffers |
| --- | --- | --- | --- |
| C++ | 1.2.0 | C++20 | Exactly 25.12.19 headers; install separately |
| Python | 1.2.0.dev0 | Python >=3.10 | `>=24.3.25,<26.0.0`; bundle supplies 25.12.19 |
| Rust | 1.2.0-dev.0 | Edition 2021; compatible toolchain and dependencies | Exactly 25.12.19; vendor tree in ZIP |
| TypeScript | 1.2.0-dev.0 | Node >=20; ES modules | 25.9.23; tarball in ZIP |

The Python dependency range permits compatible installed runtimes; the bundle
supplies its checksum-locked runtime. TypeScript's npm runtime version can differ
from the FlatBuffers compiler version; the generator's declared compatibility
range is checked during generation. C++ and Rust require their exact pins.

## Payload inventory

| Payload root | File identifier | Schema |
| --- | --- | --- |
| `open_perception_kit.metadata.AudioWindows` | `AWIN` | `audio_windows.fbs` |
| `open_perception_kit.metadata.BoxDetections` | `BDET` | `box_detections.fbs` |
| `open_perception_kit.metadata.CameraContacts` | `CCON` | `camera_contacts.fbs` |
| `open_perception_kit.metadata.Classifications` | `CLSF` | `classifications.fbs` |
| `open_perception_kit.metadata.FrameContext` | `FCTX` | `frame_context.fbs` |
| `open_perception_kit.metadata.GazeMeasurements` | `GZMS` | `gaze_measurements.fbs` |
| `open_perception_kit.metadata.InstanceSegmentationMasks` | `ISGM` | `instance_segmentation_masks.fbs` |
| `open_perception_kit.metadata.ObjectEmbeddings` | `EMBE` | `object_embeddings.fbs` |
| `open_perception_kit.metadata.ObjectTracks` | `TRKS` | `object_tracks.fbs` |
| `open_perception_kit.metadata.PerformanceMeasurements` | `PMET` | `performance_measurements.fbs` |
| `open_perception_kit.metadata.PersonPresences` | `PPRS` | `person_presences.fbs` |
| `open_perception_kit.metadata.PitchEstimates` | `PTCH` | `pitch_estimates.fbs` |
| `open_perception_kit.metadata.SegmentationMasks` | `SGMS` | `segmentation_masks.fbs` |
| `open_perception_kit.metadata.SemanticSegmentationMasks` | `SSGM` | `semantic_segmentation_masks.fbs` |
| `open_perception_kit.metadata.TrackTraces` | `TRCE` | `track_traces.fbs` |
| `open_perception_kit.metadata.TurnDetections` | `TURN` | `turn_detections.fbs` |
| `open_perception_kit.metadata.VoiceActivityDetections` | `VACT` | `voice_activity_detections.fbs` |

Use generated native payload types (`T` suffix) as API selectors. Numeric IDs and
file identifiers are diagnostic information, not substitutes for typed selection
or SDK compatibility checks. The bundle's `schemas/` contains field definitions.
Interpretation rules are in [result contracts](results.md).
