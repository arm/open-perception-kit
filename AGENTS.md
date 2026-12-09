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

# AGENTS.md

This file is the starting point for coding agents working in Open Perception Kit.

Prefer checked-in examples and documented extension surfaces over inventing new patterns.

## Workflow

For anything beyond a tiny local edit:

1. read the relevant checked-in docs and examples first
2. identify the intended extension surface before editing
3. make a short implementation and verification plan
4. implement only the changes the task needs
5. report what was verified and what was not

Update feature branches by rebasing onto their target branch. Do not merge the
target branch into a feature branch.

### Stacked pull requests

When asked to stack pull requests, use GitHub's native
[stacked pull requests](https://docs.github.com/en/pull-requests/how-tos/stacked-pull-requests)
feature:

1. keep the bottom pull request targeted at the trunk branch
2. rebase each upper branch onto the head of the pull request below it
3. target each upper pull request at the branch of the pull request below it
4. link the pull requests with the GitHub website or the Stacks REST API,
   listing pull request numbers from bottom to top
5. verify the stack membership and that each pull request shows only its layer's
   focused diff

Keep the stack linear by cascading rebases after a lower branch changes, and
merge the pull requests from bottom to top. A textual dependency between pull
requests that all target the trunk is not a native GitHub stack.

## Start here

Read these first before making substantial changes:

- [Contribution rules](.github/CONTRIBUTING.md)
- [Structural basics](docs/public/concepts/structural-basics.md)
- [Runtime basics](docs/public/concepts/runtime-basics.md)
- [Bring your model](docs/public/how-to/bring-your-model.md)
- [Custom postprocessing](docs/public/how-to/custom-postprocessing.md)
- [Python script Op](docs/public/how-to/python-script-op.md)
- [Known limitations](docs/arch/known-limitations.md)

For implementation detail and background, continue with:

- [Architectural overview](docs/arch/architectural-overview.md)
- [Op system](docs/arch/op-system.md)
- [FrameResults model](docs/arch/perception.md)
- [opkinfer](docs/arch/elements/opkinfer.md)
- [opkosd](docs/arch/elements/opkosd.md)
- [opksink](docs/arch/elements/opksink.md)

## Default extension surfaces

- `config/models/` for model descriptors and model-local opchains
- `config/models/<model>/scripts/` for model-local Python postprocessing
- `config/opchains/` for reusable multi-stage inference chains
- `config/pipelines/` for top-level runnable presets used by `opk-menu`
- `development/ops-std/postproc/` for new tensor parsers

Do not start by changing core runtime code unless the task clearly requires it.

## Artifact download ownership

Each external artifact has one download owner. Consumers must reuse the
owner's output instead of downloading the same artifact from setup scripts,
entrypoints, workflows, release scripts, or convenience wrappers.

- Models: `opk-models` and `scripts/download-models.py`.
- Demo videos: `opk-demo-media` and
  `scripts/private/download-demo-videos.sh`.

Extend the existing owner when adding an artifact in the same domain. If a new
domain needs a downloader, define one owner and remove any overlapping path in
the same change.

## Task routing

### Prepare or troubleshoot a release

Use the repository-local `$opk-release` skill for every release task, including
version selection, changelog preparation, release PRs, and release CI failures.
Read and follow [its instructions](.agents/skills/opk-release/SKILL.md) before
taking release actions.

### Add or modify a runnable pipeline
Start in:

- `config/pipelines/`
- `docs/public/how-to/media-input.md` for a concrete walkthrough.

### Bring a new model into the system

Prefer existing generic preprocessing and postprocessing for new models. Keep
model-specific tensor selection, activation, labels and thresholds in the
model-local configuration. Name reusable runtime code after its operation or
task. Add model-specific runtime code only when the model's verified contract
cannot be expressed by the existing generic extension surfaces; document that gap.

Start in:

- `config/models/<your-model>/`
- `config/opchains/` or model-local `opchain.json`

Read first:

- [Media input guide](docs/public/how-to/media-input.md)
- [Bring your model](docs/public/how-to/bring-your-model.md)

Useful checked-in examples:

- `config/models/nitec-resnet-18/`
- `config/models/yolo26n-320/`

### Add custom postprocessing
Start in:

- `development/ops-std/postproc/`
- `development/ops-std/GenericPostprocessOp.cpp`
- `development/ops-std/meson.build`

Read first:

- [Custom postprocessing](docs/public/how-to/custom-postprocessing.md)

Useful checked-in examples:

- `development/ops-std/postproc/CameraContactParser.cpp`
- `development/ops-std/postproc/YoloParser.cpp`
- `development/ops-std/postproc/ImageNetClassificationParser.cpp`

### Add Python postprocessing

Use the repository skill `$author-opk-python-postprocessor` for trusted Python
postprocessors executed through `opk-python-ops/postprocess/PythonScript`.

Start in:

- `config/models/<model>/scripts/`
- the model-local opchain or `config/opchains/`
- `config/pipelines/` when a runnable preset is required

Read first:

- [Python script Op](docs/public/how-to/python-script-op.md)

Use `development/examples/byom-blazeface/postprocess.py` and
`development/examples/byom-blazeface/opchain.json` as the primary
checked-in example. Prefer existing generated FrameResults payloads and the
official container runtime; do not begin by changing the Python bridge or core
runtime.

### Add a new structured runtime result
Use the repository skill `$evolve-perception-schema` for compatibility
classification, authored schema changes, and runtime integration. Then use
`$regenerate-perception-sdk` to update and validate the checked-in generated
C++, Python, Rust, and TypeScript SDK snapshot.

Start in:

- `tools/perception/sdk.json` for the authoritative schema and output paths
- the descriptor's `schema_dir`
- `schemas/perception/README.md` for schema evolution and compatibility rules
- `docs/arch/perception.md`
- `scripts/perception-sdk.sh`

Add persistent result shapes to the Open Perception Kit schema, then regenerate the checked-in
C++, Python, Rust, and TypeScript SDKs through the container workflow with
`./scripts/perception-sdk.sh generate`.
Do not recreate hand-written `Perception` containers or serializers. Continue into
parser, visualization, tracking, or publishing code only if the new schema payload
needs runtime support.

The Open Perception Kit SDK identity, repository paths, enabled outputs, and FlatBuffers
runtime artifact locks are owned only by `tools/perception/sdk.json`. All scripts load that
descriptor through `tools/perception/sdk_config.py`; generated integrations and
manifests are derived outputs and must not be edited independently. Raw flowdata
manifests are verified before OPK-specific copyright and formatting decoration.

### Regenerate the Open Perception Kit snapshot
Use `$regenerate-perception-sdk` during implementation when authored SDK inputs
change or `./scripts/perception-sdk.sh check` reports drift. This workflow
updates tracked generated sources and prepares them for a normal source commit.
It does not create release ZIPs.

### Author or generate SDK documentation
Use `$regenerate-perception-sdk` for SDK guides, package READMEs, and generated
requirements/reference pages. Author consumer prose and executable examples in
`docs/public/sdk/` as directly readable Markdown. Docusaurus renders those pages;
`tools/perception/documentation.py` derives the checked-in reference and package
copies through the existing `generate` and `check` workflow. Read
`docs/arch/sdk-maintenance.md` for ownership and verification. Never hand-edit
documentation under `generated/open_perception_kit/`.

### Package an Open Perception Kit release
Use `$package-open-perception-kit-release` only after the authored and generated SDK
snapshot is committed. This workflow creates and verifies the deterministic ZIP,
checksum, and provenance sidecar without regenerating checked-in sources.

### Add or modify overlay rendering
Start in:

- `development/elements/opkosd/opkosd.cpp`

Only do this after the FrameResults schema payload and parser output are clear.

### Add or modify an app under `apps/`
Start in:

- `apps/<app-name>/`
- `metadata/AGENTS.md` if the app consumes OPK JSON metadata

Prefer simple, self-contained app code unless there is already an established shared pattern to reuse.

For browser apps that consume metadata:

- use SDK payload types for compatibility and explicit producer references for input selection, not layer order or semantic labels
- define the coordinate-space policy explicitly before mapping detections into UI or gameplay
- use `VideoFrame` dimensions when available and treat other dimension recovery as heuristic
- treat left/right assignment and mirrored-camera behavior as app-level logic
- add smoothing and dropout handling before using metadata for realtime control
- document whether control uses rectangle center, edge, or another anchor point
- keep app-specific assumptions in the app README so they do not become implicit contract

### Update docs
Ground doc changes in checked-in code and config.

Avoid hardcoded counts of changing inventories such as models, plugins,
packages, or files. Refer to the list or supported set instead of restating its
size. Preserve numerical contracts, generated statistics, and dated measurements.

- `docs/public/index.md`
- `docs/public/concepts/structural-basics.md`
- `docs/public/how-to/bring-your-model.md`
- `docs/public/how-to/custom-postprocessing.md`

## Important repository facts

- Branch and commit-message rules are documented in `.github/CONTRIBUTING.md`.
- The active runtime code lives under `development/`.
- Video-processing elements currently assume `BGRA` caps unless the task explicitly changes the contract.
- Runtime result data is carried downstream as FrameResults through `FrameResultsMeta`.
- OpChain loop execution is driven by `loopId`.
- `opkperformance` appends `PerformanceMeasurementsT` FrameResults payloads; `opkosd` renders supported FrameResults overlays.
- `opkcomm` publishes serialized FrameResults packets for file/stdout output.
- `opksink` currently owns the WebRTC, HTTP, and control WebSocket stack.

### Configuration versions

- Each descriptor JSON Schema owns its `x-opk-supported-version`. Update the
  affected schema when releasing a new configuration format; rebuild native
  readers and regenerate/check the SDK receipt. Do not hard-code compatibility
  versions in readers.
- Pipeline, Model, and OpChain JSON use string `MAJOR.MINOR.PATCH` versions,
  initially `"1.0.0"`, independent of the OPK release. `tools/perception/sdk.json`
  is a tooling descriptor, not a configuration-version contract.
- A major mismatch is an error; a minor mismatch warns and continues; patch
  differences are ignored at runtime. Other schema and semantic checks still apply.
- Increment the individual file's patch with every edit within the same major/minor,
  including annotations or dependency changes. New major/minor contracts reset patch
  to zero and require matching readers, schemas, tests, and migration notes.
- CI configs and profiles, the clang-tidy baseline, and
  `development/ops-python/runtime.json` are intentionally not versioned.
- Follow [Configuration compatibility](docs/public/concepts/configuration-compatibility.md)
  and preserve the full version when serializing descriptors.

## Build and validation

- `./scripts/build.sh debug [true|false]`
- `./scripts/build.sh release [true|false]`
- `./scripts/build.sh clean`
- `./scripts/build.sh debug true`
- `meson test -C ./development/build-active --print-errorlogs`
- `./scripts/gen-doc.sh` to generate and validate docs and PlantUML images in build output; add `--with-api` for Doxygen
- `./scripts/serve-docs-plain.sh`
- `./scripts/serve-docs.sh`

Incomplete verification step available:

- runtime changes: build with tests and run `meson test`
- config or pipeline changes: if `./tools/opk-menu` exists, use `./tools/opk-menu -p <pipeline-id-or-path>`
- docs or diagrams: run `./scripts/gen-doc.sh`

## Agent guardrails

- Use `const` wherever mutation is not needed, including local variables, parameters,
  and pointer/reference targets when the API permits it.
- Keep parameter types and `cv-qualifiers` identical in function declarations
  and definitions.
- Reuse checked-in patterns before inventing new ones.
- Keep docs aligned with `config/` and `development/`.
- When replacing behavior, delete obsolete code, stale tests, old docs, and
  legacy entrypoints in the same change. Do not keep compatibility shims unless
  the current supported contract explicitly requires them.
- Prefer the container workflow.
- If a task is actually blocked by current architecture, say so and cross-check [Known limitations](docs/arch/known-limitations.md).
