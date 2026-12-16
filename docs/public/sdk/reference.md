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

<!-- Generated from tools/perception/generator-inputs/reference.md and SDK metadata. Run ./scripts/perception-sdk.sh generate; do not edit the public reference copy directly. -->

This reference is generated from the SDK descriptor, language integrations, and
verified generation receipts. It describes SDK **1.7.0**, independently
of the OPK product version. Use the copy shipped with your package when versions differ.

## Requirements

| Language | Package version | Requirement | FlatBuffers |
| --- | --- | --- | --- |
| C++ | 1.7.0 | C++20 | Exactly 25.12.19 headers; install separately |
| Python | 1.7.0.dev0 | Python >=3.10 | `>=24.3.25,<26.0.0`; bundle supplies 25.12.19 |
| Rust | 1.7.0-dev.0 | Edition 2021; compatible toolchain and dependencies | Exactly 25.12.19; vendor tree in ZIP |
| TypeScript | 1.7.0-dev.0 | Node >=20; ES modules | 25.9.23; tarball in ZIP |

The Python dependency range permits compatible installed runtimes; the bundle
supplies its checksum-locked runtime. TypeScript's npm runtime version can differ
from the FlatBuffers compiler version; the generator's declared compatibility
range is checked during generation. C++ and Rust require their exact pins.

## Payload inventory

| Payload root and contract | File identifier | Schema |
| --- | --- | --- |
| [`open_perception_kit.metadata.AudioWindows`](results.md#audio-observations) | `AWIN` | `audio_windows.fbs` |
| [`open_perception_kit.metadata.BoxDetections`](results.md#image-geometry) | `BDET` | `box_detections.fbs` |
| [`open_perception_kit.metadata.BoxPromptInputs`](results.md#continuing-prompts) | `BPRM` | `box_prompt_inputs.fbs` |
| [`open_perception_kit.metadata.CameraContacts`](results.md#classifications-and-decisions) | `CCON` | `camera_contacts.fbs` |
| [`open_perception_kit.metadata.Classifications`](results.md#classifications-and-decisions) | `CLSF` | `classifications.fbs` |
| [`open_perception_kit.metadata.FilteredDetections`](results.md#detection-exclusions) | `FDET` | `filtered_detections.fbs` |
| [`open_perception_kit.metadata.FrameContext`](results.md#identities-and-references) | `FCTX` | `frame_context.fbs` |
| [`open_perception_kit.metadata.FrameIdentity`](results.md#match-metadata-to-a-video-frame) | `FRID` | `frame_identity.fbs` |
| [`open_perception_kit.metadata.GazeMeasurements`](results.md#classifications-and-decisions) | `GZMS` | `gaze_measurements.fbs` |
| [`open_perception_kit.metadata.InferenceRegion`](results.md#inference-region-snapshots) | `IREG` | `inference_region.fbs` |
| [`open_perception_kit.metadata.InstanceSegmentationMasks`](results.md#masks) | `ISGM` | `instance_segmentation_masks.fbs` |
| [`open_perception_kit.metadata.ObjectEmbeddings`](results.md#tracking-and-embeddings) | `EMBE` | `object_embeddings.fbs` |
| [`open_perception_kit.metadata.ObjectTracks`](results.md#tracking-and-embeddings) | `TRKS` | `object_tracks.fbs` |
| [`open_perception_kit.metadata.PerformanceMeasurements`](results.md#performance-and-validation-boundaries) | `PMET` | `performance_measurements.fbs` |
| [`open_perception_kit.metadata.PersonPresences`](results.md#classifications-and-decisions) | `PPRS` | `person_presences.fbs` |
| [`open_perception_kit.metadata.PitchEstimates`](results.md#audio-observations) | `PTCH` | `pitch_estimates.fbs` |
| [`open_perception_kit.metadata.PromptAssociation`](results.md#continuing-prompts) | `PRAS` | `prompt_association.fbs` |
| [`open_perception_kit.metadata.ScopedPersonPresences`](results.md#classifications-and-decisions) | `SPRS` | `scoped_person_presences.fbs` |
| [`open_perception_kit.metadata.SegmentationMasks`](results.md#masks) | `SGMS` | `segmentation_masks.fbs` |
| [`open_perception_kit.metadata.SemanticSegmentationMasks`](results.md#masks) | `SSGM` | `semantic_segmentation_masks.fbs` |
| [`open_perception_kit.metadata.TextPromptInputs`](results.md#continuing-prompts) | `TPRM` | `text_prompt_inputs.fbs` |
| [`open_perception_kit.metadata.TrackTraces`](results.md#tracking-and-embeddings) | `TRCE` | `track_traces.fbs` |
| [`open_perception_kit.metadata.TurnDetections`](results.md#audio-observations) | `TURN` | `turn_detections.fbs` |
| [`open_perception_kit.metadata.VisualPromptInputs`](results.md#continuing-prompts) | `VPRM` | `visual_prompt_inputs.fbs` |
| [`open_perception_kit.metadata.VoiceActivityDetections`](results.md#audio-observations) | `VACT` | `voice_activity_detections.fbs` |

Use generated native payload types (`T` suffix) as API selectors. Numeric IDs and
file identifiers are diagnostic information, not substitutes for typed selection
or SDK compatibility checks. The bundle's `schemas/` contains field definitions.
Interpretation rules are in [result contracts](results.md).
