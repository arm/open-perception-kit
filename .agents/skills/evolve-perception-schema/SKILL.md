---
name: evolve-perception-schema
description: Evaluate, add, or evolve Open Perception Kit FlatBuffers schemas and integrate their runtime semantics. Use for changes under schemas/perception, new FrameResults payloads, compatibility reviews, release-impact decisions, or complex features that require schema updates. This skill owns authored schema design and compatibility; use regenerate-perception-sdk for checked-in generated outputs and package-open-perception-kit-release for distributable ZIP bundles.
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


# Evolve Open Perception Kit Schema

Apply the repository's schema policy, make the smallest compatible authored
change, and define its runtime semantics before regenerating derived SDK files.

## Establish Context

1. Read the applicable `AGENTS.md` files.
2. Read `schemas/perception/README.md` completely.
3. Inspect `tools/perception/sdk.json`, affected `.fbs` files, and runtime
   producers and consumers.
4. Determine the comparison base. Prefer the target branch or its merge base;
   use `HEAD` only for evaluating uncommitted changes.
5. Run the bundled evaluator before editing:

   ```bash
   python3 tools/perception/evaluate_schema_change.py \
     --base origin/main
   ```

## Classify the Change

- **No schema change:** no schema-driven SDK release impact.
- **Compatible addition:** append table fields or add a payload root; increment
  an SDK MINOR release.
- **Breaking change:** remove, rename, reorder, retype, or reinterpret published
  fields; require an SDK MAJOR release and define migration behavior.
- **Unclear semantics:** stop and document the compatibility decision before
  editing.

Treat changes to `common.fbs` as schema-set-wide. FlowData v0.7.1 payload IDs depend
only on the canonical fully qualified root name, so schema edits retain identity.
Stable IDs do not prove wire or semantic compatibility. OPK consumers accept exact
or same-major SDK identities; publishers own that promise. SDK 1.0 intentionally
breaks from earlier content-derived IDs without aliases or packet conversion.

## Implement Authored Inputs

1. Edit schemas only under `schemas/perception/metadata/`.
2. Preserve published field order, types, defaults, root types, and file
   identifiers unless intentionally making a breaking change.
3. Give every new transportable root a unique four-character file identifier,
   one `root_type`, and initial `schema_major` and `schema_minor` fields.
4. Record the required SDK release impact and update `version` in
   `tools/perception/sdk.json` independently of the OPK product version.
5. Update affected runtime producers, consumers, inspection tools, tests, and
    documentation.
   Consumer semantics belong in `docs/public/sdk/results.md`; compatibility and
   migration guidance belong in `docs/public/sdk/compatibility.md`. Update relevant
   quick-start examples when the public API changes. The generated payload
   inventory is derived from receipts; do not maintain another list by hand.
   Add new roots to the relevant section's `SDK payloads` annotation in `results.md`
   so the generated inventory links to their contract.
6. Add old/new fixture tests when mixed-version behavior matters.

Do not edit `generated/open_perception_kit/`, generated build integrations, or manifests
in this workflow.

## Hand Off Generation

After authored inputs and runtime semantics are settled, apply
`$regenerate-perception-sdk` to regenerate, inspect, and validate the checked-in
C++, Python, Rust, and TypeScript SDK snapshot. Commit authored and generated source changes
together through the normal repository workflow.

Do not build a release ZIP during implementation. After the complete snapshot
is committed and explicitly selected for release, apply
`$package-open-perception-kit-release`.

## Validate Schema Decisions

Re-run the evaluator after editing and resolve every error:

```bash
python3 tools/perception/evaluate_schema_change.py \
  --base origin/main
```

Run tests for the runtime behavior that produces or consumes the payload. Let
`$regenerate-perception-sdk` own SDK drift checks and generated-source review.

## Report

Summarize the compatibility classification, required SDK version bump, changed
roots, transitively affected payloads, runtime semantics, migration behavior,
and fixture coverage. State whether generation has been handed off and whether
a release bundle is intentionally out of scope.
