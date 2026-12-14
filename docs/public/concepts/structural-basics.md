---
title: Structural Basics
sidebar_position: 1
sidebar_label: Structural Basics
description: Learn where Open Perception Kit stores models, opchains, pipelines, media, scripts, source code, and docs.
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


# Structural Basics

This page explains where users usually need to put their own files and which folders matter for day-to-day use.

## What will you learn from this documentation?

If you follow this page successfully, you will learn where OPK expects models, opchains, pipeline presets, media files, scripts, and source changes to live.

At the end of this page, you should be able to place new files in the right folders and tell when a task can stay in `config/` versus when it must move into `development/`.

## The folders most users need

### `config/`
This is the most important folder for normal usage.

- `config/models/` stores model folders. Put `model.json` (or non-empty
  `model-<variant>.json` files for colocated multi-stage models), usually a basic and
  minimal `opchain.json`, and `index.md` here. A local development model can sit beside
  its descriptor in the bind-mounted checkout. Published artifacts included in
  container images use descriptor `hfDownload` metadata; only explicitly
  allowlisted repository-local binaries enter the Docker build context.
- `config/opchains/` stores reusable multi-stage pipelines, for example detector + secondary model chains.
- `config/pipelines/` stores the top-level presets shown by `opk-menu`.

### `data/`
Use this for your own test media.

- `data/images/` is the easiest place for still-image tests.
- `data/videos/` is the easiest place for video-file tests.

### `docs/`
These contain the project documentation.

- `docs/public/index.md` is the root landing page.
- `docs/public/getting-started/` contains setup and quick-start pages.
- `docs/public/how-to/` contains practical task guides.
- `docs/public/concepts/` contains conceptual background pages.
- `docs/public/getting-started/binary-release.md` documents direct integration
  of the release archives.
- `docs/public/docs-config.json` defines the docs site label, navigation, and sidebar grouping.
- `docs/public/assets/` contains images referenced by public Markdown pages.
- `docs/public/static/` contains assets served at site-root URLs. Generated diagrams stay in build output.
- `docs/arch/` contains developer-facing architecture notes.
- `docs/plantuml/` contains shared PlantUML diagram sources.

### `scripts/`
This contains the main helper scripts you are expected to run.

- `scripts/build.sh` builds the runtime.
- `scripts/serve-docs.sh` and `scripts/serve-docs-plain.sh` serve the docs.
- `scripts/gen-doc.sh` generates the local documentation site; rerun it explicitly after edits.
- `scripts/container-manager.py` opens the host-side [container cleanup menu](../how-to/webrtc-turn.md#manage-containers).
- `scripts/private/` contains internal helper scripts. Most users do not need to call them directly.

### `tools/`
This contains helper tools created or used by the project.

- `tools/opk-menu` is the launcher used to run pipeline presets. In an
  interactive terminal, use Up/Down or `j`/`k` and Enter, or type a pipeline
  number and press Enter. The VS Code run tasks call it for normal launches
  from the host side container or remote host container.

## When you need the source tree

Many users will not need to touch `development/`, but this depends on whether an existing postprocessor already fits the model output.

If the model can reuse an existing parser, you can usually stay in `config/`.
If the model needs a new parser or output handling logic, you will also need to work in `development/`, most often under `development/ops-std/postproc/` and the related postprocess registration.

## What users normally change

For normal bring-your-own-content work, the usual edit points are:

1. `config/models/` for your own models
2. `config/pipelines/` for your own input/output presets
3. `data/images/` and `data/videos/` for your own media
4. `index.md` files in the matching config folders when you want to document your addition

If no existing postprocessor matches your model output, add this to the list:

5. `development/ops-std/postproc/` for a new parser and the matching postprocess registration

## The normal runtime path

The usual flow is:

1. select a pipeline preset from `config/pipelines/`
2. that preset starts a GStreamer pipeline
3. `opkinfer` loads an OpChain from `config/opchains/` or `config/models/*/opchain.json`
4. the OpChain loads one or more model descriptors from `config/models/`
5. the result is shown or published by the downstream elements

You only need the deeper `development/` source tree if this flow is not enough for your use case or if your model output needs a new postprocessor.

## Common VS Code tasks

The Dev Container provides VS Code tasks for normal development:

- **00 Build Project** builds the runtime.
- **00 Run project with menu** opens the interactive `opk-menu` pipeline list.
- **00 Run project and select pipeline** prompts for a pipeline and runs it directly.
- **00 Run project with latest pipeline** reruns the last selected pipeline.
- **01 Clean Project** cleans build artifacts.
- **02 Build Tests** builds with tests enabled.
- **03 Run Tests** runs the test suite.

These tasks run inside the active Dev Container. If you run the equivalent commands manually, use the **Docker shell**.

## Quality checks

The container installs `opk-ci`, which is used for many local and CI checks.

Run this in the **Docker shell** for help:

```bash
opk-ci --help
```

You can also run the configured pre-commit checks manually:

```bash
pre-commit run --all-files
```

`pre-commit run` checks only staged files by default. Use `--all-files` when you want to check the whole working tree.

For the same checks through `opk-ci`, use:

```bash
opk-ci --pre-commit-check
```

Use `opk-ci --pre-commit-fix --list-of-files <path>...` when you want the
pre-commit formatter and license checks to update files in place. CI uses
`opk-ci --ci-pr-checks --pr-target-branch <branch>` for pull requests and
`opk-ci --ci-full-checks` for the full/nightly quality gate.

## What should you have at the end of this document?

By the end of this page, you should have:

- a practical map of the folders that matter for normal OPK work
- a clear understanding of the usual edit points for models, pipelines, and media
- a simple rule for when source-code changes are actually needed

Success looks like this: you can decide where to add a model, where to edit a pipeline, and whether your task stays in configuration or requires runtime code changes.

[Back to Concepts](/concepts)
