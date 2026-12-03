---
name: regenerate-perception-sdk
description: Author, generate, and validate Open Perception Kit SDK documentation and the checked-in C++, Python, Rust, and TypeScript snapshot. Use for docs/public/sdk guides, package READMEs, requirements/reference generation, schemas, tools/perception/sdk.json, generator changes, or SDK drift. Owns documentation examples and generation checks; does not create release ZIP bundles.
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


# Regenerate Open Perception Kit

Update the repository's generated SDK and documentation snapshot from authored inputs and leave a
reviewable, commit-ready source diff. Do not create release artifacts.

## Confirm the Workflow

Use this workflow when implementation requires new generated C++, Python, Rust, or TypeScript SDK
sources. The outputs are normal tracked repository files and must be committed
with the authored inputs that produced them.

Do not use `package` as a substitute for regeneration. Packaging consumes the
checked-in snapshot and never updates generated source files. Use
`$package-open-perception-kit-release` only after the implementation snapshot is
committed and ready to release.

## Inspect Inputs

1. Read `tools/perception/sdk.json` and `schemas/perception/README.md`.
2. Inspect applicable `AGENTS.md` files and the authored input changes.
3. Preserve unrelated working-tree changes.
4. Confirm that the normal tracked generator sources in `tools/flowdata-sdk`
   are present. Updates are manual source changes; do not fetch or update them
   automatically. Generation receipts use local content hashes, not a separate
   Git checkout or remote reference.
5. If schemas changed, apply `$evolve-perception-schema` first to classify
   compatibility and record the required SDK release impact.

## Author SDK documentation

Read `docs/arch/sdk-maintenance.md` and the affected `docs/public/sdk/` pages.
That directory is the sole authored source for consumer guides and executable
examples. `tools/perception/documentation.py` assembles the generated reference,
package READMEs, and offline copies. Do not edit those outputs or maintain a
second README source under generator inputs.

- Lead with the reader's task, prerequisites, working commands, and expected output.
- Keep each language guide focused on installation, one packet-reading example,
  and language-specific API/ownership details. Use the shared synthetic packet.
- Document shared semantics once in `results.md`, and compatibility/forwarding
  once in `compatibility.md`. Keep runtime internals and release procedures in
  architecture documentation.
- Derive versions, requirements, and payload inventory from the descriptor,
  generated integrations, and verified receipts. Never infer semantics from field
  names or introduce another schema parser or dependency manifest.
- Preserve complete examples in Markdown fences. Tests extract the actual reader
  code; do not create separately maintained copies for tests.
- For a new payload or changed meaning, update the consumer contract and relevant
  example/negative case before regeneration. State unsupported semantics explicitly.

## Regenerate

Run from the repository root with the OPK development container running:

```bash
./scripts/perception-sdk.sh generate
```

The wrapper executes inside the configured OPK container. Start it with
`./scripts/quick_start.sh` when necessary, or set `OPK_CONTAINER` when using a
non-default container.

Generation atomically replaces:

- `generated/open_perception_kit/`
- `development/perception/meson.build`

The SDK tree also contains `docs/`, a bundle README, per-language READMEs, and
offline package references. Documentation inputs and outputs are covered by the
generation receipt. Site preparation stages these verified pages without invoking
the generator. Prose changes require `generate` and `check` too.

It also verifies raw FlowData manifests, applies project formatting and license
decoration, writes the SDK generation receipt, and validates the final
snapshot. Never edit these outputs by hand.

## Review the Generated Diff

Inspect authored inputs and generated outputs together:

```bash
git status --short -- \
  schemas/perception \
  tools/perception/sdk.json \
  tools/flowdata-sdk \
  generated/open_perception_kit \
  development/perception/meson.build

git diff --stat -- \
  schemas/perception \
  tools/perception/sdk.json \
  tools/flowdata-sdk \
  generated/open_perception_kit \
  development/perception/meson.build

git diff --check
```

Confirm that:

- generated payload identities and schema-set digests changed only as expected
- C++, Python, Rust, and TypeScript APIs describe the same payload set
- generated CMake, Meson, and Python bridge integrations remain present
- the generation manifest records the intended SDK and tool versions
- obsolete generated files disappeared when their authored inputs were removed
- documentation-only changes preserve schema digests, payload identities, and APIs
- package READMEs and offline references match the authored guides and SDK version

## Validate

Run the canonical drift and release-tool tests:

```bash
./scripts/perception-sdk.sh check
python3 tools/perception/tests/test_release.py
python3 tools/perception/tests/test_documentation.py
```

For documentation changes, also run `./scripts/gen-doc.sh` and
`./scripts/gen-doc.sh --prepare-publish`. The documentation tests must execute the
C++, Python, Rust, and TypeScript/ES module readers and their failure cases. A skip
does not verify that language. Check exact imports, package inclusion, rendered
requirements, unresolved substitutions, and local reference links. Report network
or toolchain failures separately from source inspection.

Run affected runtime tests and builds when generated APIs are consumed by
runtime code:

```bash
./scripts/build.sh debug true
meson test -C /work/development/build --print-errorlogs
```

Do not run `package` merely to validate implementation output. `check` is the
correct source-snapshot validation command.

## Prepare the Source Commit

Keep these files in the same normal source commit when they changed together:

- authored schemas and `tools/perception/sdk.json`
- the tracked `tools/flowdata-sdk` sources when manually updated
- `generated/open_perception_kit/`
- `development/perception/meson.build`
- runtime integrations, tests, and documentation
- authored `docs/public/sdk/` pages and documentation-generation tooling

Stage or commit only when the user requests it. Never include `artifacts/` in
the implementation commit.

## Report

State the authored inputs, generated outputs, SDK version, payload identity
changes, example executions, documentation/package checks, and anything not run. Do not call the snapshot
commit-ready if `check` fails or generated files contain unexplained changes.
