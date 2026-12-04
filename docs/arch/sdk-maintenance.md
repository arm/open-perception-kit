---
title: SDK maintenance
sidebar_label: SDK maintenance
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

# SDK maintenance

Consumer instructions live in the [SDK guides](../public/sdk/index.md).
`./scripts/perception-sdk.sh` is the supported command surface for `generate`,
`check`, `package`, `verify`, and `install-dev`.

## Ownership

| Input | Owner |
| --- | --- |
| Consumer prose and executable examples | `docs/public/sdk/*.md`, except the generated `reference.md` |
| Generated requirements and linked payload inventory | `docs/public/sdk/reference.md`; generated from SDK metadata and `tools/perception/generator-inputs/reference.md` |
| Field definitions | `schemas/perception/metadata/` |
| SDK identity, paths, dependency locks | `tools/perception/sdk.json`, loaded through `sdk_config.py` |
| SDK documentation assembly | `tools/perception/documentation.py` |
| Generated bindings, documentation, READMEs, receipts | `generated/open_perception_kit/`; never hand-edit |
| Site staging and rendering | `scripts/private/generate_docs.py` |

Author directly readable Markdown with one reader task per page. Public pages
must contain complete prose, working links, and no generation placeholders.
The reference page's checked-in tables come from verified upstream receipts and
actual package/build metadata. Its template is internal tooling, not a public page.
Do not add a second dependency list, schema parser, or manually maintained payload
inventory. Keep shared semantics in `results.md` and compatibility in
`compatibility.md`; architecture pages describe runtime implementation details.

**Docusaurus is the primary documentation renderer.** Through the existing Arm
renderer, it consumes `docs/public/` directly, including the complete generated
reference. GitHub and local Markdown readers see the same content. A prose edit
can be previewed without SDK regeneration; no package copies are overlaid on the site.

SDK generation refreshes the public reference and assembles package READMEs,
offline copies, and the example packet. Python installs the reference as package
resources. Each generated page identifies its source. Package READMEs identify
the SDK version and make the bundled reference authoritative; website links are
explicitly current-version supplements. Offline copies keep SDK-internal links local.

Payload-to-contract links come from `<!-- SDK payloads: RootName -->` annotations
immediately below section headings in `results.md`. These assign the meaning's
location; the receipt still owns the inventory. Generation rejects missing,
duplicate, or obsolete assignments.

## Generate and check

### Host shell

Run at the repository root with the OPK container running. The SDK wrapper enters
that container; the documentation commands launch their own documentation container:

```bash
./scripts/perception-sdk.sh generate
./scripts/perception-sdk.sh check
./scripts/gen-doc.sh
./scripts/gen-doc.sh --prepare-publish
```

### OPK development container

Enter from the host with `./scripts/enter_cli.sh`, then run at `/work`:

```bash
python3 tools/perception/tests/test_documentation.py
python3 tools/perception/tests/test_release.py
```

Run `gen-doc.sh` from the host, not from this shell. Running the Python test commands
on the host instead would use the host's dependencies and may skip language checks.

The documentation tests extract the examples from Markdown, build/run them against
the generated packages, and exercise the shared fixture, empty results, unavailable
producers, incompatible identities, and invalid packets. Container tools must be
available for full coverage. A skipped example is not a verified example.

The generation receipt hashes authored documentation, reference template, assembly
tool, examples/fixture inputs, and package outputs. `check` also compares the public
reference with its verified SDK copy, without modifying either. Before committing
a prose edit, regenerate the package copies just like other SDK outputs. Raw FlowData receipts are verified before
OPK-owned decoration. FlowData sources are tracked locally; commands never fetch
or update the generator. Version changes require regeneration; product-only
version changes do not alter SDK identity.

Use `$regenerate-perception-sdk` for this workflow. It also checks Plumber's SDK
dependency and the embedded WebUI snapshot. Review authored and generated changes
together; documentation-only changes must not change schemas or payload identities.

## Package a committed snapshot

Use `$package-open-perception-kit-release` after the snapshot is committed:

```bash
./scripts/perception-sdk.sh package --output-dir artifacts --expect-version <sdk-version>
./scripts/perception-sdk.sh verify artifacts/open-perception-kit-<sdk-version>.zip --require-sidecars
```

Packaging verifies the receipt and consumes the checked-in documentation without
running the generator, `flatc`, or formatters. It builds the Python wheel and
assembles the language packages, reference, schemas, and manifests. Fixed archive
timestamps, permissions, ordering, and compression make identical inputs reproducible.
Dirty tracked inputs are rejected unless `--allow-dirty` is explicitly requested
for a local experiment; provenance then records that state.

For offline builds, use `--artifact-dir /path/to/sdk-cache`. This read-write cache
must contain the descriptor-locked Python build wheels, FlatBuffers runtime wheels,
Rust crates, and npm runtime archive. Online builds download missing locked files
atomically; all filenames and SHA-256 values are verified.

The ZIP manifest describes reproducible contents. Commit and dirty state belong
only to the external `.zip.provenance.json`; `.zip.sha256` covers the ZIP bytes.
Release CI embeds the same verified triplet in both architecture packages.
