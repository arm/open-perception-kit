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

# Open Perception Kit Schema Evolution Workflow

This directory contains the FlatBuffers schemas used to generate the Open Perception Kit
C++, Python, Rust, and TypeScript SDKs. This document defines how to add or evolve schemas, choose
versions, evaluate compatibility, regenerate the SDKs, and validate a change.

Consumer-facing contracts and examples live in [the SDK guides](../../docs/public/sdk/index.md).
Update their result and compatibility pages when changing public semantics; their
package copies and payload inventory are regenerated with the SDK.

## Sources of Truth

- `schemas/perception/metadata/` contains the complete authored schema set.
- `tools/perception/sdk.json` owns the SDK name and version, schema and
  output paths, FlowData generator location, exact FlatBuffers version, and
  release-tool checksums.
- `development/meson.build` owns the independent OPK product version.
- `generated/open_perception_kit/` contains derived C++, Python, Rust, and TypeScript SDK output.
- `generated/open_perception_kit/open-perception-kit-manifest.json` is the generation receipt.
- `scripts/perception-sdk.sh` is the supported command surface for generation,
  drift checking, packaging, verification, and development installation.
- `tools/perception/evaluate_schema_change.py` evaluates schema compatibility
  and required SDK release impact against a Git revision.

Do not edit generated files, generated build integrations, or manifests by
hand. Change the schemas or `tools/perception/sdk.json`, then regenerate them.

## Workflow Boundaries

Open Perception Kit work has separate concerns:

1. Use `$evolve-perception-schema` to design or change authored schemas, assess
   compatibility, record the required SDK release impact, and update runtime semantics.
2. Use `$regenerate-perception-sdk` during implementation to materialize and
   validate the tracked C++, Python, Rust, and TypeScript SDK snapshot. Commit these generated
   files normally with their authored inputs.
3. Use `$package-open-perception-kit-release` only from a committed release snapshot
   to create and verify the distributable ZIP and sidecars. Packaging never
   regenerates checked-in files.

Do not use release packaging to obtain generated sources, and do not create a
release bundle merely to validate implementation drift.

## Compatibility Model

Compatibility has distinct layers:

1. **FlatBuffers wire compatibility** determines whether old and new schema
   definitions can interpret the same payload bytes.
2. **Generated payload identity** determines whether an SDK recognizes a blob
   as a known typed payload. The FlowData generator derives the numeric payload
   ID solely from the canonical fully qualified root name. Schema contents,
   includes, file locations, and SDK versions do not change that ID. Renaming
   a root changes its identity; retyping fields without renaming it does not.
3. **SDK API compatibility** covers generated C++, Python, Rust, and TypeScript names, fields,
   types, build requirements, and runtime semantics.

Compatible additions retain typed access to existing fields. Stable IDs do not
make incompatible edits safe: readers must check SDK identity before interpreting
payloads. OPK accepts `exact_match` and `compatible_match` (same SDK name and major
version), and rejects `name_mismatch` and `version_mismatch`. Schema digests are
diagnostic only, not compatibility gates. The generator applies the same-major
rule even to major zero; OPK publishers must honor the compatibility promise.

SDK 1.0 adopts FlowData v0.7.1's name-derived IDs and requires coordinated producer
and reader upgrades. Earlier content-derived IDs are not supported through typed
access. No legacy aliases or packet conversion are provided.

Unknown payload entries can be preserved when forwarding. This is different from
preserving unknown fields inside a recognized payload: older C++ and Rust readers
can lose those fields when decoding and repacking known types.

The generation manifest records the complete schema-set SHA-256, every payload
identity, the SDK version, the generator version, the exact FlatBuffers
identity, and hashes for all generated files. Packaging verifies this receipt
and does not regenerate the SDK.

## Versioning Policy

SDK 1.0 uses packet and package version `1.0.0`. The major version reflects
incompatible changes from 0.1.3; upgrade producers and consumers together.
Intermediate development snapshots did not promise interoperability;
rebuild against the release SDK.

SDK packet and package versions come from `tools/perception/sdk.json`,
independently of the OPK product version. OPK 0.1.4 ships SDK 1.0.0.
SDK 1.0.1 updates the compiler and C++/Python/Rust FlatBuffers artifacts to
25.12.19 without changing the schemas. The TypeScript runtime remains pinned to
25.9.23 because an npm 25.12.19 package is unavailable. Generation and package
verification check this pin against the generator's declared TypeScript runtime
compatibility range; it is not an exact compiler-version requirement.
OPK generation preserves the existing concrete C++ verifier signatures: upstream
25.12.19 emits templates that would otherwise break callers taking verifier
function/member addresses. Raw FlowData receipts are verified before this
compatibility postprocessing, which is recorded in the OPK generation receipt.
Python binding postprocessing likewise runs after raw receipt verification:
accessors reuse existing module imports, retaining local imports only when needed, and `typing` is
imported directly because it is part of every supported Python runtime. Generated
imports do not silently swallow interpreter exceptions.
SDK 1.2.0 adds `AudioWindows` observations. Classifications reference them through
the existing `subject_id` field; no audio-specific member is added to the
published `Classification` table. Windows and their assessments travel in the
same packet. The PR-only embedded-window proposal was not a published contract.

SDK 1.7 adds `ScopedPersonPresences` (`SPRS`) to isolate cropped decisions from
legacy readers that ignore 1.6's appended coverage field. Existing schemas and
root identities remain unchanged. Coverage is required semantically in the new
root. C++ assessment factory and TypeScript structural-object compatibility
postprocessing runs after raw receipt verification and is recorded in the OPK
receipt. Rust's existing 1.6 Args fields are retained; the historical 1.5
exhaustive-literal migration is documented in the
[consumer compatibility guide](../../docs/public/sdk/compatibility.md).

Apply the schema compatibility impact to the SDK version:

- Increment **MAJOR** for an incompatible generated API or semantic contract,
  including removed or renamed public fields, changed field types, changed
  meanings, or removed payload roots.
- Increment **MINOR** for backward-compatible additions, including a new payload
  root or an optional field appended to an existing table. Existing root IDs stay
  stable; readers need a new SDK to access newly introduced types or fields.
- Increment **PATCH** for compatible generator, packaging, documentation, or
  implementation fixes that do not change the public schema contract. If a
  generator update changes the public generated API, version according to that
  API impact instead.

Each transportable root currently includes `schema_major` and `schema_minor`
fields initialized to `1.0`. Treat these values as payload-level format markers,
not as a substitute for the SDK version or generated payload identity. Changing
a FlatBuffers default can cause old bytes to be interpreted using the new
default, so do not bump these defaults as a routine versioning mechanism. A
proposal to use them for negotiation must first define explicit serialization,
reader behavior, and mixed-version tests.

Every new transportable root must have:

- one `root_type`
- one unique four-character ASCII `file_identifier`
- initial `schema_major:ushort = 1` and `schema_minor:ushort = 0` fields
- a namespace under `open_perception_kit.metadata`

Never reuse an existing file identifier for another root. Keep the root type and
file identifier stable for the lifetime of a payload family. If a new contract
is intentionally unrelated to the old one, create a new root with a new file
identifier instead of silently repurposing the old identity.

## FlatBuffers Evolution Rules

Apply these rules to published tables, enums, unions, and structs:

- Add new table fields only at the end of the field list.
- Do not reorder existing fields.
- Do not change an existing field's scalar width, signedness, element type, or
  table type.
- Do not change a published default value.
- Do not remove a field slot. Deprecate it while preserving its position when
  removal from generated accessors is necessary.
- Treat field renames as generated API breaks even when the wire slot is
  unchanged.
- Append enum and union values; never renumber or reuse published values.
- Avoid `required` fields. Adding a required field is incompatible with older
  payloads and older writers.
- Treat any change to a FlatBuffers `struct` as breaking because structs have a
  fixed inline layout.
- Prefer tables for data expected to evolve.

Shared definitions in `common.fbs` affect every root that includes them. Their
IDs remain stable, but public APIs and semantics may change, so review and test
shared edits as schema-set-wide changes.

`LayerInfo.producer`, when present, identifies the concrete runtime producer.
Its instance ID is unique within the running pipeline and, together with the SDK
payload type, addresses an output. Its component is the canonical Op or element
type, and its implementation is the configured parser, script, or processing
implementation. Component/implementation names provide provenance and diagnostics;
they do not substitute for payload types or concrete output addresses.

## Continuing Box Prompts

`request.fbs` owns the reusable `RequestEnvelope`, `RequestDestination` and
`RequestApplication` definitions. `box_prompt_inputs.fbs` adds the `BoxPromptInputs`
input root (`BPRM`); `prompt_association.fbs` adds the `PromptAssociation` result
root (`PRAS`). These are compatible additions and require a MINOR SDK release.
The 1.3.0 development SDK includes these roots.
Existing payload schemas and their name-derived IDs remain unchanged; the
schema-set digest and generated SDK APIs include the added roots. Consumers need
the regenerated SDK to access the new payloads through typed APIs.

The envelope uses unsigned 64-bit request IDs and revisions. IDs are nonzero,
unique for the controlling session's lifetime and never reused in that session;
replacement revisions increase strictly from 1 without wrapping. A request's
destination is stable. `UntilReplaced` is the only supported application policy.
These are semantic validation rules, rather than FlatBuffers `required` fields.
Readers must validate them before accepting present inputs.

`BoxPromptInputs.payload` is optional. An empty input has neither a payload nor
an invented request identity. A present payload requires a complete envelope
and a box whose finite normalized continuous coordinates satisfy
`0 <= left < right <= 1` and `0 <= top < bottom <= 1`, in the upright, unmirrored
target image. FlatBuffers structural validity does not establish these rules.
Absence selects the network's no-prompt policy; it is not a cancellation command.
Prompt inputs are separate buffer metadata, not outgoing perception results.

`PromptAssociation` records the envelope and controlling `session_id` actually
used to produce the associated layer's results on `parent_id` media. The session
identity must survive replacement, cancellation and controller handover so a
late result cannot be mistaken for another session's reused numeric request ID.
Emit it only for prompted results. Unprompted or skipped execution must not emit
an old request identity. The application protocol defines session acquisition
and termination; the input root does not own that transport lifecycle.

Run the focused C++, Python, Rust and TypeScript round trips in the development
container after generation:

```bash
OPK_SDK_ARTIFACT_DIR=/opt/opk-deps/open-perception-kit-artifacts \
  python3 tools/perception/tests/test_prompt_schema.py
```

The artifact directory is an optional cache for the descriptor's checksum-locked
Rust dependencies. The test uses the existing SDK dependency preparation code
and temporary consumer projects; it does not create a release bundle or modify
generated sources.

## Add a New Payload

1. Confirm that the result is persistent runtime data and belongs in the shared
   FrameResults contract rather than in model-local configuration or temporary
   operation state.
2. Reuse suitable tables from `common.fbs`. Add a shared definition only when
   multiple payload families have the same semantics.
3. Add a focused `.fbs` file under `schemas/perception/metadata/`. Use the
   existing payload files as templates.
4. Define the item tables, then define one transportable root table containing
   `schema_major`, `schema_minor`, optional `LayerInfo`, and the payload data.
5. Add one `root_type` and choose a descriptive, unique four-character
   `file_identifier`.
6. Record that a new payload normally requires a MINOR SDK release.
7. Hand off to `$regenerate-perception-sdk` and regenerate all configured SDK
   outputs:

   ```bash
   ./scripts/perception-sdk.sh generate
   ```

8. Review the generated C++, Python, Rust, and TypeScript API, payload IDs, schema-set digest, and
   manifest diff. Do not review only the `.fbs` file.
9. Add the required producer and consumer support. Common integration points are
   `development/ops-std/postproc/`, `development/elements/opkosd/`, tracker or
   performance elements, and Plumber inspection or comparison code.
10. Add tests for construction, serialization, deserialization, empty and
    optional fields, and the runtime behavior that consumes the payload.
11. Run the validation workflow below from a clean committed snapshot.

Example root shape:

```flatbuffers
include "common.fbs";

namespace open_perception_kit.metadata;

table ExampleResult {
  object:open_perception_kit.metadata.ObjectMeta;
  value:float;
}

table ExampleResults {
  schema_major:ushort = 1;
  schema_minor:ushort = 0;
  layer:open_perception_kit.metadata.LayerInfo;
  results:[open_perception_kit.metadata.ExampleResult];
}

root_type ExampleResults;
file_identifier "EXRS";
```

The identifier above is illustrative. Check the complete schema set before
selecting it for a real payload.

## Evolve an Existing Payload

Before editing a published schema:

1. Classify the proposed change as additive, API-breaking, wire-breaking, or a
   semantic change.
2. Run `python3 tools/perception/evaluate_schema_change.py --base <revision>`
   to establish the current compatibility baseline.
3. Identify all roots that include the changed file. Changes to `common.fbs`
   have wider impact than changes local to one root.
4. Decide whether the edit honors the published same-major contract. A stable
   payload ID or successful decoding alone does not prove semantic compatibility.
5. Prefer appending an optional table field for an additive change.
6. For an incompatible or meaning-changing redesign, consider a new root and
   file identifier so both contracts can coexist during migration.
7. Record the required SDK release impact according to the public API and semantics.
8. Regenerate and inspect all payload and manifest changes.
9. Add old/new fixture tests when mixed-version behavior matters. Test old
   payload bytes with the new schema and new payload bytes with the old schema,
   and state which direction is supported.

## Validation Workflow

Run the fastest schema-specific checks first:

```bash
./scripts/perception-sdk.sh check
python3 tools/perception/tests/test_release.py
PYTHONPATH="generated/open_perception_kit/python/src:tools/plumber" \
  python3 -m unittest discover \
  -s tools/plumber/tests \
  -p 'test_frame_results_*.py'
```

For runtime-facing changes, build the elements with tests and run Meson tests:

```bash
./scripts/build.sh debug true
meson test -C ./development/build-active --print-errorlogs
```

After the complete authored and generated snapshot is committed, hand off to
`$package-open-perception-kit-release` to create and verify the release bundle:

```bash
./scripts/perception-sdk.sh package \
  --output-dir artifacts \
  --expect-version <MAJOR.MINOR.PATCH>

./scripts/perception-sdk.sh verify \
  artifacts/open-perception-kit-<MAJOR.MINOR.PATCH>.zip \
  --require-sidecars
```

The package must contain the schemas, generated C++ SDK, generated Python wheel,
generated TypeScript npm package, matching FlatBuffers Python and TypeScript
runtimes, build integrations, release manifest, provenance, and checksum
sidecars. Use the project's pre-release package repository or release channel
for review candidates; do not weaken manifest or checksum validation.

## Review Checklist

- The change follows the FlatBuffers evolution rules above.
- The SDK version matches its API and semantic impact.
- Every root has one unique `file_identifier` and stable root identity.
- Shared-schema impact has been reviewed across all dependent roots.
- Generated C++, Python, Rust, and TypeScript outputs and manifests were regenerated, not edited.
- Runtime producers and consumers use the generated types.
- Compatibility expectations and migration behavior are covered by tests.
- `check`, release tests, affected builds, and affected runtime tests pass from
  a clean committed snapshot.
- The candidate bundle was packaged and verified before deployment.

## Continuing Text and Visual Prompts

`TextPromptInputs` (`TPRM`) and `VisualPromptInputs` (`VPRM`) reuse the continuing
request envelope. These focused roots are compatible additions. `PromptAssociation`
appends optional `matches`, mapping each emitted object ID to a stable caller group
ID in that consumed request revision. Existing root identifiers and field defaults
are unchanged. The 1.3.0 development SDK includes these additive contracts.

Text groups contain a unique nonempty UTF-8 `group_id`, one category description,
and an optional display name. Visual groups contain a unique ID, optional display
name, a reference index and one normalized box in that reference. Dense category
indices are revision-local implementation details. References own complete upright
unmirrored packed RGB8 pixels; width, height and byte count must agree. References
are neither target frame IDs nor external resource handles. Multiple groups can
share a reference index. Full images and their boxes are preserved independently
of target-frame geometry.

The initial host implementation bounds groups to 16, reference count to 4, each
reference dimension to 2048, and aggregate RGB bytes to 16 MiB per revision. Group
IDs/display names are at most 128 bytes and descriptions at most 1024 bytes. NUL,
invalid UTF-8, empty IDs, duplicate IDs and empty/whitespace-only descriptions are
rejected. Text packets are at most 64 KiB; visual packets at most 16 MiB + 64 KiB.
These are defensive host defaults, not measured device requirements. MobileSAM's
4096-byte packet limit is unchanged. Encoder token bounds are additional model
constraints; preparation must fail explicitly rather than truncate a category.

Validation operates on verified wire views before copying. Reference count and
aggregate byte limits count repeated/aliased FlatBuffers tables too. Accepted
payloads own private immutable packet storage; generated const views borrow that
owner. Applications may immediately release their source bytes. An absent payload
selects the no-prompt policy; a present empty group list is malformed. In command
submissions the request envelope remains required for acknowledgement identity.

Group matching is separate from instance identity. Each emitted box and mask object
must be mapped explicitly when both are present; array position is not a join key.
Successful empty results retain the request association with no matches; failed or
skipped inference emits no successful association. Old PRAS readers retain the old
request-level semantics but cannot report group matches. An old decode/repack loses
unknown match fields; the mixed-reader fixture records this limitation. New query
consumers must require group matching for emitted query objects.

Ingress codec registrations expose their per-format limits through
`promptCodecCapabilities()`. `opkprompt` defaults to `formats=BPRM`; a host accepting both query formats
explicitly selects `formats=TPRM,VPRM`. Its read-only `capabilities` property
is JSON describing those enabled decoders. This is ingress admission policy,
not model support: the existing destination `OpInterfacePromptConsumer` check
still validates the buffer-pinned format before execution. The explicit setting
is necessary because commands may arrive before the downstream chain is running;
ingress does not load or inspect model files. Invalid/disabled-format submissions
leave the active revision intact.

The controller retains at most eight semantic revisions and 64 MiB of owned
semantic allocations, including queued/cancelled revisions and payload borrowers.
Shared payload owners are charged once. Rejected updates do not change the active
revision or request history. A transient incoming decoded packet can coexist with
that retained budget during validation; transport bytes and encoder workspace are
separate allocations. Learned prepared state must enforce its own bounded budget.
