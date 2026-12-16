---
title: SDK compatibility
sidebar_position: 7
description: Validate packet identity, preserve unknown data, and upgrade SDK consumers.
---
<!-- Generated from docs/public/sdk/compatibility.md; edit the source and run ./scripts/perception-sdk.sh generate. -->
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

# SDK compatibility

Check the outer packet and its **SDK producer identity before typed access**.
Then validate the selected results' [semantics](results.md). These are separate
checks: an accepted version does not guarantee usable geometry or measurements.

## Accepting a packet

| Result | Consumer action |
| --- | --- |
| Decode fails / `valid()` is false | Reject and report the decoding error. Do not interpret it as an empty result. |
| `exact_match` | Expected SDK name and identical valid version: typed access is permitted. |
| `compatible_match` | Expected name and same SemVer major: known types remain accessible. New types or fields may be unavailable. |
| `name_mismatch` or `version_mismatch` | Reject typed interpretation; retain original bytes if transport policy permits opaque forwarding. |

The expected name is `open_perception_kit`. The same-major rule also applies to
major zero. Schema digests identify builds for diagnostics; they are not acceptance
gates. SDK identity describes the serializer, whereas `LayerInfo.producer` identifies
the processing operation that produced a result. Neither field authenticates a sender.

## Versions and upgrades

The SDK version is independent of the OPK product release and of Pipeline, Model,
and OpChain configuration versions. Package prereleases use `.dev0` in Python and
`-dev.0` in npm/Cargo; packet identity uses the descriptor's `MAJOR.MINOR.PATCH`.
Use the [generated reference](reference.md) to identify the actual snapshot.

- **Major:** incompatible API, wire, or semantic changes; coordinate producer and
  consumer upgrades.
- **Minor:** compatible additions; upgrade a consumer to use new payloads or fields.
- **Patch:** compatible tooling, implementation, or documentation corrections.

Payload IDs derive from fully qualified root names, not schema contents. Adding a
field retains the ID; renaming the root changes it. Stable IDs do not make breaking
schema edits compatible. Payload `schema_major`/`schema_minor` fields are format
markers, not an alternative SDK negotiation mechanism.

SDK 1.0 replaced the earlier content-derived payload IDs and requires coordinated
upgrades from pre-1.0 SDKs. There are no legacy typed aliases or automatic packet
converters. `PitchEstimates` requires SDK 1.1 or later; interpreting `AudioWindows`
subjects requires SDK 1.2 or later. Applying `FilteredDetections` requires SDK
1.5 or later. Older readers can still see and process the original boxes. Older
same-major readers may forward these unknown payloads but cannot infer their meaning.

`FrameIdentity` requires SDK 1.4 or later. It is an additive payload; existing
payload identities and field meanings are unchanged. Older packets may omit it;
do not substitute an observation ID or assume a missing frame ID is zero.
The opkcomm JSON wrapper's `frame_counter` now mirrors the packet's frame ID,
or is `null` when unavailable, instead of counting publications independently.
Consumers must allow gaps, repeated delivery of the same frame ID, and restarting
the sequence for a new stream run. This wrapper behavior change is separate from
the additive SDK schema change.

`InferenceRegion` requires SDK 1.6 or later;
this additive root retains existing payload identities. SDK 1.6 also appends
optional `observed_image` fields to `Classification` and `PersonPresence`.
Old bytes decode with absent coverage, which means unknown, not full-frame.
Older readers can read existing fields but ignore coverage. In particular, SDK 1.6
crop decisions under the legacy `PersonPresences` identity can be misrepresented
as whole-scene absence by older renderers. A co-upgrade warning does not prevent
that interpretation, and SDK 1.7 cannot repair packets already emitted by 1.6.
Upgrade those producers/readers or retain the historical packets without spatial
interpretation; do not reconstruct coverage from configuration or producer names.

SDK 1.7 adds `ScopedPersonPresences` with a distinct root identity (`SPRS`), reusing
the existing items without changing legacy schemas or IDs. Each item requires
valid coverage semantically, not through a FlatBuffers `required` field. Native
cropped decisions use only this new root; verified full-frame decisions retain
the legacy root. SDK 1.5/1.6 typed readers skip the unknown scoped payload while
other known results remain accessible, and opaque relays preserve it. No typed
presence match means unavailable, never a negative scene verdict. New readers
treat absent coverage in old `PersonPresences` as unknown.

### Assessment construction APIs

SDK 1.6 appended `observed_image` to `Classification` and `PersonPresence`.
SDK 1.7 restores the SDK 1.5 typed C++ function-pointer signatures for
`CreateClassification` and `CreatePersonPresence` alongside their explicit-coverage
1.6 overloads. Defaults belong only to the legacy overloads, avoiding ambiguous
ordinary calls. Object-API overloads and native `*T` fields remain available.
`CreateClassificationDirect` retains its 1.6 signature; migration of a 1.5 typed
pointer to that function still requires the appended coverage argument. Its
single-overload address remains usable with `auto`.

TypeScript constructed and unpacked assessment objects keep `observedImage` as
`ImageSpaceT | null`, including the 1.6 reader contract. Legacy structural packing
inputs use `ClassificationPackInput` or `PersonPresencePackInput` from the respective
generated module; these allow omitted coverage. Pack them with
`ClassificationT.prototype.pack.call(input, builder)` (or `PersonPresenceT`), then
use the normal FlatBuffers table/vector builders. Do not type a legacy input as a
complete reader object. Packing treats missing, `undefined`, and `null` as absent;
constructors still default to `null`. The low-level
`Classification.createClassification` factory keeps its optional coverage offset.

Rust 1.5 exhaustive `ClassificationArgs` and `PersonPresenceArgs` literals require
migration for the field appended in 1.6. This was a source-compatibility gap, not
an unchanged exhaustive-literal contract. SDK 1.7 preserves the current 1.6 fields:
add `observed_image: None`, or use `..Default::default()` for unused fields. Neither
form invents full-frame coverage. The native `*T` object API remains available.
This runnable Cargo test demonstrates both migrations:

```rust
use open_perception_kit::fb::open_perception_kit::metadata::{
    Classification, ClassificationArgs, PersonPresence, PersonPresenceArgs,
};

#[test]
fn assessment_args_migration() {
    let mut builder = flatbuffers::FlatBufferBuilder::new();
    let args = ClassificationArgs { subject_id: Some(7), ..Default::default() };
    let value = Classification::create(&mut builder, &args);
    builder.finish(value, None);
    let value = flatbuffers::root::<Classification>(builder.finished_data()).unwrap();
    assert_eq!(value.subject_id(), Some(7));
    assert!(value.observed_image().is_none());

    builder.reset();
    let args = PersonPresenceArgs {
        object: None, result: None, subject_id: Some(7), observed_image: None,
    };
    let value = PersonPresence::create(&mut builder, &args);
    builder.finish(value, None);
    let value = flatbuffers::root::<PersonPresence>(builder.finished_data()).unwrap();
    assert_eq!(value.subject_id(), Some(7));
    assert!(value.observed_image().is_none());
}
```

## Forwarding and editing

| Requirement | Approach |
| --- | --- |
| Byte-exact relay or archival | Keep and forward the original packet bytes. |
| Forward an envelope with unknown entries | Reserialization preserves opaque unknown and undecodable entries. |
| Modify known results | Create native payloads and publish them in a new envelope. Preserve required referenced observations too. |
| Add application-private data | Use `external_key` and the language's opaque-payload API. Own the identifier namespace and byte format. |

Serialization stamps the current SDK's identity. C++ and Rust can lose unknown
fields inside recognized payloads when unpacking and repacking. Python and
TypeScript retain stored payload blobs when simply reserializing; constructing
new payloads from unpacked objects likewise cannot retain fields they do not know.

Typed iteration skips entries that are unknown or cannot be decoded as the
requested type. Therefore, no typed match means *unavailable or undecodable*, not
proof that the producer ran and found nothing. Rust exposes per-entry errors through
`entries()`; the other facades do not provide equivalent public per-entry diagnostics.
Consumers requiring complete accounting must not infer success from typed counts alone.
The C++ `count_entries<T>()` method counts all entries carrying a type's ID without
decoding them, including unreadable blobs. Compare that count with typed access
when validating singleton payloads such as `FrameIdentity`.

## Upgrade checklist

1. Pin the target language package and its dependencies.
2. Check the producer SDK major and required payload availability.
3. Run saved representative packets through the new consumer, including empty,
   unknown, incompatible, and malformed cases.
4. Recheck producer selection and semantic validation; successful decoding alone
   is insufficient.
