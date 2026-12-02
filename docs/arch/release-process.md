---
sidebar_position: 15
sidebar_label: Release packages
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


# Release packages

The [Release workflow](../../.github/workflows/release.yml) builds and publishes
OPK packages through a manual `workflow_dispatch` run. Merging a pull request
or pushing to `main` does not start a product release.

## Licence evidence before publication

`ReleaseTool.py stage-legal` collects original notices for the dependencies
present in each artifact: resolved Meson sources, native backends, installed
Python packages where applicable, and checked-in browser assets. The maintained
component inventory is [`docs/third-party-licenses.md`](../third-party-licenses.md),
copied unchanged as `third-party-licenses.md`. Deployment images include original
notices from installed Python packages; architecture archives leave out packages
supplied by the host but keep the NumPy BSD notice for headers compiled into the
PythonScript module. The SDK ZIP carries its own wheel notices.

`validate-package`, the offline archive smoke, and image `validate-legal`
check the staged original notice files directly, including embedded upstream
attributions, and reject missing required files, empty files and symlinks.
The release recipe omits Python runtime packages, including NumPy's bundled
GNU libraries; `validate-package` rejects those GNU libraries anywhere in an
archive.
Architecture packages and images require OPK's `LICENSE`, `NOTICE`,
`third-party-licenses.md` and licence-page copy. Deployment validation also requires NumPy and FlatBuffers
Python notices; Cairn uses the native component set. Architecture archives
additionally require the ExecuTorch notices.
SDK bundle verification also requires
the licence page, `LICENSE` and `NOTICE`.

Before publication, download both built architecture archives, the Debian
packages, and the SDK packages from the Release workflow run's Actions artifacts.
Download `opk-sbom-source.json` from its Actions artifact named
`opk-sbom-source-<run_id>-<attempt>`. Compare the artifacts with the
[maintained inventory](../third-party-licenses.md) and confirm the shipped
components, versions, licences, notices, and any corresponding-source
obligations. The source SBOM scans the checkout; the built artifacts establish
what is actually distributed.
Update the [Apache-2.0 release evidence](apache-2.0-release-evidence.md) for
the selected commit and built artifacts before answering the licence check.

The protected `release` environment pauses the first publishing job after
the archives, Debian packages, SDK packages, and source SBOM are built. Its
reviewer must inspect those artifacts, complete the inventory review, and verify
the intellectual property review link in EXPKITS-1229 before approving publication.

### Reference strategy

The public [CMSIS Solution extension](https://github.com/Open-CMSIS-Pack/vscode-cmsis-solution/tree/1e71906aa81d3a018b0d30abe7e7e09e0017d765)
provides the reference for OPK's licence overview, automated source-header checks,
and dependency reports. Its `LICENSE` links to the dependency report and retains
the full Apache text; `LICENSE-Apache-2.0` provides a standalone copy. Its
`scripts/update-tpip.ts` flags new dependencies and changed licence metadata for
manual attention, and `scripts/tpip-reporter.ts` produces a release-versioned
Markdown report. The released `v1.72.0` Linux x64 VSIX was also inspected: it
contains these reports, the licence files and extracted JavaScript bundle notices.

OPK implements these practices through its existing `opk-ci` checks and
`ReleaseTool.py` collector. It uses Arm's combined copyright, SPDX and Apache
short-notice header without an email address in the copyright notice.
Copyright years reflect actual
contributions; upstream ownership is preserved. OPK keeps full original
dependency texts available offline, including backend transitive notices, and
uses `LICENSES/Apache-2.0.txt` for its standalone licence text. See the
[contribution rules](../../.github/CONTRIBUTING.md#copyright-and-licence-notices).

## Source and version

Run the workflow from `main`. It uses `github.sha` and the committed version,
with no custom dispatch inputs or generated prerelease versions. Package and
publication jobs use the same resolved commit SHA.

The production-docs job requires the workflow ref to be `main` and the
source commit to be in `main`'s history. Selecting another branch or tag can
publish packages before failing this check.

[`ReleaseTool.py prepare`](../../scripts/release/ReleaseTool.py) validates these
checked-in inputs before packaging:

| Input | Requirement |
| --- | --- |
| `development/meson.build` | Product version in stable `MAJOR.MINOR.PATCH` form |
| `tools/perception/sdk.json` | Independent SDK version in stable `MAJOR.MINOR.PATCH` form, with `package_prerelease: false` |
| `generated/open_perception_kit/python/pyproject.toml` | Python package version equals the SDK version |
| `generated/open_perception_kit/rust/Cargo.toml` | Cargo package version equals the SDK version |
| `CHANGELOG.md` | Non-empty `## [<version>]` section for the product version |

The product and SDK versions are independent: OPK 0.1.4 ships SDK 1.0.0.
The SDK version also identifies packet producers; product releases do not change it.
The `prepare` job checks the product version for an existing GitHub tag, release,
or Artifactory destination. An existing product version stops the workflow.
Before publication, the ARM build compares the SDK crate with crates.io.
Reuse requires an identical, non-yanked crate and unchanged consumer files in
an earlier released SDK bundle, including the Python wheel and TypeScript
package. Changed payloads require a new SDK version; missing release evidence
or unavailable checks stop the workflow. Generation receipts may differ.
A crate link in the release's Artifactory list can rule out a different SDK
before downloading its archive. Matching or inconclusive notes still require
comparing the packaged SDK files.
Up to 100 release runs can wait while one runs the checks and publishes.
If another publisher wins a Cargo upload race, the workflow continues only
after verifying the registered checksum and yank status.

In a release-preparation PR, update the product version and changelog section.
Select the SDK version separately in `tools/perception/sdk.json`; generation
keeps the exact `open_perception_kit` dependency in `tools/plumber/pyproject.toml`
aligned with the SDK package version.
Check `docs/third-party-licenses.md` against current dependency pins and
licence sources, and update it for added, removed, or changed components.
Verify the release surfaces and original notice files for components that will
ship. Regenerate and check the SDK and WebUI:

```bash
./scripts/perception-sdk.sh generate
./scripts/opksink-web.sh generate
./scripts/perception-sdk.sh check
./scripts/opksink-web.sh check
./scripts/pre-commit/run.sh
```

Follow the repository's [release skill](../../.agents/skills/opk-release/SKILL.md)
for version selection and the remaining preparation checks. Commit the sources
and generated outputs together.

After the preparation PR merges and the selected source has passed its checks,
start **Actions → Release → Run workflow**, selecting `main`, or use:

```bash
gh workflow run release.yml --repo arm/open-perception-kit --ref main
```

This command starts publication.

## Builds and artifacts

Native Ubuntu 24.04 jobs build the `opk-deployment-base` target in the
[Dockerfile](../../Dockerfile) for `linux/amd64` and `linux/arm64`, then extract
the release packages from the local images.

The release archive and Debian builds enable MLWL on both architectures. For local
builds, add `--build-arg OPK_MLWL=enabled` to include it in the archive, runtime
Debian package and deployment image.
The package contains the shared runtime,
checksum receipt and original notices; the Vulkan loader and device driver
remain host dependencies. The offline smoke checks that the MLWL module loads,
not device inference. Local `docker buildx build --load` runs the same build and
smoke without publishing an image or release.

Archive packaging stages only the JSON descriptors and OpChains from the
selected directories under `config/models/`. Their `hfDownload` entries retain
the pinned repository, revision, filename, and SHA-256 for user downloads.
Model binaries are excluded from release archives, deployment images, and
Cairn images, and are not required to build those artifacts.

Descriptor-schema validation resolves `$ref` and `$dynamicRef` targets, including
fragments and embedded schema scopes, from the packaged schema tree alone. Missing
targets fail even when `validate-package` runs without `--repo-root`; network and
unpackaged file retrieval are disabled. The build image installs the validation
dependencies from `requirements/common.txt`. Install that requirements file when
running schema/package validation in a separate Python environment. Other release
commands, such as identity preparation and licence checks, remain standard-library-only.

The existing quick-start development flow uses the `opk-models` stage and
`scripts/download-models.py`. The standard OPK model sources are public;
quick-start CI downloads the pinned artifacts anonymously, without an `HF_TOKEN`
secret. Archive builds and their smoke checks do not use `opk-models`, download models
or receive Hugging Face credentials. Optional authentication for custom private or gated models
remains available through the existing downloader; see
[Bring your model](../public/how-to/bring-your-model.md).

Users of release archives download models separately before running OPK; see
[Download models](../public/getting-started/binary-release.md#download-models).
Deployment containers mount the user's downloaded model directory read-only.
The shared `opk-release-sources` Docker stage excludes each descriptor's
`modelFile` path and its `.part` file before copying build inputs. This covers
custom filenames regardless of extension; `.dockerignore` also excludes known
model formats. Deployment and Cairn copies use those filtered inputs.

The build verifies ExecuTorch package checksums and embeds the checked-in SDK
ZIP, checksum, and provenance under `share/opk/open-perception-kit`. Legal
files from the ExecuTorch Debian input are copied into the archive, including
its source commit when available. The build checks SDK provenance
against the source commit without regenerating the SDK. The Arm job extracts
the Python wheel and prepares the Rust crate for publication.

The same native jobs build the existing `opk-runtime-deb` and `opk-demo-deb`
Meson targets. The demo package includes model binaries downloaded by
`opk-models`. The `.deb` files are uploaded as Actions artifacts named
`opk-debian-<architecture>-<run_id>-<attempt>` for `amd64` and `arm64`, then
published unchanged to Artifactory and the GitHub Release.
Demo videos are not included; provide your own video input.

For product version `<version>` and SDK version `<sdk-version>`, the release produces:

| Artifact | Destination |
| --- | --- |
| `opk-<version>-linux-x86_64.tar.gz` | Actions, Artifactory, GitHub Release |
| `opk-<version>-linux-aarch64.tar.gz` | Actions, Artifactory, GitHub Release |
| `opk-runtime_<version>-1_<architecture>.deb` (`amd64`, `arm64`) | Actions, Artifactory, GitHub Release |
| `opk-demo_<version>-1_<architecture>.deb` (`amd64`, `arm64`) | Actions, Artifactory, GitHub Release |
| `open_perception_kit-<sdk-version>-py3-none-any.whl` | Actions and Artifactory publisher input |
| `open_perception_kit-<sdk-version>.crate` | Actions, Artifactory publisher input, and crates.io |
| `opk-sbom-source.json` | Actions and GitHub Release |
| `opk-sbom-open-perception-kit-crate.json` | Actions and GitHub Release |

Both SBOMs use CycloneDX and include the Arm disclaimer. The SDK ZIP is embedded
in each architecture archive. In the Release workflow run, download
`opk-sbom-source.json` from Actions artifact
`opk-sbom-source-<run_id>-<attempt>` and
`opk-sbom-open-perception-kit-crate.json` from Actions artifact
`opk-sbom-open-perception-kit-crate-<run_id>-<attempt>`. After publication,
both files are assets of GitHub Release `v<version>`. Documentation is
published as a site.

## Publication order

1. `prepare` validates the product and SDK versions and source commit, then checks
   product publication destinations. Native builds and source SBOM generation follow.
   Quick-start smoke, SDK tests, and Meson tests also run.
2. `artifactory` waits for the builds, the source SBOM, and all required test
   workflows. It collects the architecture archives, the Debian packages for
   `amd64` and `arm64`, the wheel, and the crate in
   `opk-release-artifacts`, then calls `upload-to-artifactory.yaml` in
   `Arm-Debug/open-perception-kit-publisher`. It waits for success and retrieves the
   published download URLs.
3. `perception-crates-io-publish` verifies the crate, generates its SBOM, and
   publishes it to crates.io only if that SDK version is absent. It rechecks the
   published checksum before deciding whether to skip authentication and upload.
4. `github-release` waits for both publishers, checks again for an existing
   `v<version>` release, and publishes the architecture archives, Debian packages,
   and SBOMs at the selected commit. Release notes include the changelog entry,
   source commit, archive and Debian package SHA-256 values, and Artifactory links.
5. `publish-docs` calls
   [Publish Docs (Production)](../../.github/workflows/docs-publish-production.yml)
   with the release commit to validate and publish the production site.
6. `latest-release-tag` force-updates the `latest_release` Git tag to that commit
   after production docs succeed. Setup guides clone this moving tag; numbered
   `v<version>` tags remain unchanged. A failed release leaves `latest_release`
   pointing to the previous successful release.

A push to `main` separately starts the
[staging documentation workflow](../../.github/workflows/docs-publish.yml).

Do not overwrite published versions. The early check prevents product version
reuse; an unchanged SDK can be shared by several product releases. The later
GitHub check catches a release created during the run. A
failed run can still leave packages or a GitHub Release behind, with no
automatic rollback. Check completed jobs and publisher runs before retrying.

## Package validation

[`ReleaseTool.py validate-package`](../../scripts/release/ReleaseTool.py) checks
the staged payload before archiving:

- Native plugins and runtimes, architecture, RUNPATH, and ELF dependencies.
- PythonScript's native module and type stub, with Python packages supplied by the host environment.
- Selected model descriptor directories and their local model/OpChain references, without model binaries.
- SDK ZIP, checksum, provenance, and descriptor schemas.
- Legal documents and exclusion of source headers and SDK build files.

Both architecture images run the same
[package smoke](../../scripts/release/smoke-opk-package.sh) in the
`opk-deployment-base` stage without network access, as a non-root user:

```bash
OPK_PYTHON_RUNTIME_VENV=/path/to/venv scripts/release/smoke-opk-package.sh \
  opk-<version>-linux-<architecture>.tar.gz \
  development/tests/python_script_op/runtime_environment.py
```

The deployment image prepares the Python virtual environment before the
network-disabled smoke runs. The smoke checks licence evidence, plugin
discovery, PythonScript execution with that host environment, and `opksink`
startup. It needs no model files and performs no inference. Model-dependent
runtime tests remain in the development and quick-start test suites. The
archive remains unchanged and is published without rebuilding.
