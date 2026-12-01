---
title: Configuration Compatibility
sidebar_label: Configuration Compatibility
sidebar_position: 3
description: Configuration version ownership, compatibility guarantees, dependencies, and migration.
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


# Configuration compatibility

Every pipeline preset, OpChain, and model descriptor must declare a string
version in `MAJOR.MINOR.PATCH` form. Current Model contracts use major 2, OpChains use major 3,
and pipeline presets use major 1. This configuration version is independent of the OPK
product version, model artifact format, dependency package versions, and
FrameResults payload format.

## OpChain format 3: mandatory stage roles

OpChain readers require major version 3 and a three-segment ID on every Op,
`<library>/<role>/<operation>`. For example, `opk-onnx-ops/Inference` becomes
`opk-onnx-ops/inference/Inference`. Remove any separate stage `role` field.
The factory receives the final segment. The library and operation continue to
determine default instance IDs, including across the two uses of PythonScript.
Format 2 chains are rejected by major-version validation. Model and Pipeline
versions are unchanged. OpChain schema resources now live under `config/schemas/v3`;
`x-opk-supported-version` owns the compatibility version.

Migrate each operation according to its selected responsibility:

| Operations | Role |
| --- | --- |
| InferenceController | `controller` |
| Inference backends | `inference` |
| GenericImagePreprocess, PaddleOcrPreprocess | `image-preprocess` |
| GenericAudioPreprocess, TurnDetector | `audio-preprocess` |
| MobileSamBoxInput, YoloePromptPack | `input-preprocess` |
| GenericPostprocess, YoloeInstancePostprocess, terminal PythonScript | `postprocess` |
| YoloePromptPrepare, YoloePromptCollect, intermediate PythonScript, other intermediate work | `intermediate-process` |

OpChain 3.1.0 adds the optional `sampling` attribute on `GenericImagePreprocess`.
Omitting it selects `nearest`, matching explicit `nearest` on CPU and GPU.
Use `bilinear` with CPU preprocessing and an RGB or BGRA source.
Starting with 3.1.0, the built-in CPU image writer can set
`inferenceInstance` to name its destination when other tensor writers intervene.
Omit it to use the adjacent inference Op. The built-in Vulkan writer requires
implicit adjacency and rejects an explicit target.

Use `3.0.0` for a role-only migration. Set the chain version to `3.1.0` when adopting
explicit sampling or image targeting. Preserve its other attributes,
instance identities, bindings and loop IDs. Update custom operations to expose the
corresponding runtime capability; controllers implement `OpInterfaceController`.
The general validator no longer infers roles from names or positions. Missing,
unknown and unsupported roles are errors. The native layouts of `OpChainContext` and `TensorParser::Input` also changed.
Rebuild and deploy native vendor Ops and tensor parsers with matching OPK headers and runtime,
validate migrated chains, and run the intended pipelines.


## Where to update the supported version

**Each descriptor JSON Schema owns its `x-opk-supported-version` value.**
Python and C++ readers load their supported version from that schema; they do
not maintain independent version tables. `tools/config_versions.py` contains only
the shared Python comparison logic.

When releasing a new configuration-format version, update the affected schema
metadata together with the format implementation, schemas, tests, and migration
notes. Do not add supported-version literals to individual readers. Changing
this metadata selects compatibility expectations; it does not implement new fields
or convert existing files. For a new major, update the corresponding schema
resources/dispatch and semantic validation as part of implementing that format.

Native validation reads this metadata from its embedded schemas. Python model
provisioning and SDK/setup/release readers load it from the corresponding schema
file. Rebuild native binaries after changing a runtime schema; Docker copies the
SDK schema with its installed helpers. SDK generation records schema and tool
hashes, so run `./scripts/perception-sdk.sh generate` and `check` after changing
SDK tooling or schemas.

JSON Schemas validate version **syntax**; readers apply major/minor compatibility
against the shared table before schema validation. A standalone schema check is
not a replacement for the OPK configuration checker.

An individual file's patch-only edit is not a new format release: increment that
file's patch, not the table or unrelated files. The table's patch identifies the
released format revision but is ignored when checking compatibility. OPK product
releases remain independently versioned in `development/meson.build`.

## Version ownership

| Contract or dependency | Authoritative source | Owner and compatibility boundary |
| --- | --- | --- |
| Pipeline JSON | `config/schemas/v1/pipeline.schema.json` | OPK launcher maintainers own the preset format and execution semantics. |
| OpChain JSON | `config/schemas/v3/opchain.schema.json` and its referenced Op schemas | OPK Op maintainers own ordering, loops, and built-in attributes. Custom Op authors own their attributes. |
| Model JSON | `config/schemas/v2/model.schema.json` | OPK model integration maintainers own tensor and preprocessing declarations. Model authors own the artifact and its export requirements. |
| SDK descriptor JSON | `tools/perception/sdk.json` and `tools/perception/sdk_config.py` | SDK tooling maintainers own its dependency locks, generator inputs, and release fields. It has no configuration-format version. |
| OPK runtime and native plugins | `development/meson.build` | OPK maintainers own the product version. Use native components from the same release or source checkout. |
| SDK packet and package version | `tools/perception/sdk.json` | SDK maintainers version APIs and payload semantics independently of the product. OPK 0.1.4 includes SDK 1.0.0. |
| Inference frameworks | `Dockerfile` dependency versions and `development/ops-*/meson.build` build integration | Backend maintainers select the packaged framework. Exported models must be supported by that framework. |
| Open Perception Kit and FlatBuffers | `schemas/perception/`, `tools/perception/sdk.json`, and the generated SDK manifest | Schema maintainers own payload semantics; the SDK descriptor owns generator inputs and exact FlatBuffers artifacts. |
| Embedded Python dependencies | `development/ops-python/runtime.json` and `tools/perception/sdk.json` | Python Op maintainers own NumPy; the SDK descriptor owns FlatBuffers. Use the supplied container or matching binary release runtime. |

JSON Schema resources are embedded into the native validator at build time.
Editing a schema file does not teach an already built launcher or runtime a new
format. Rebuild after changing the authored schemas. The repository checker
reads the live schema bundle so CI can validate those changes too.

## Compatibility rules

Readers compare the file version with the contract version they implement:

| Component | Mismatch behavior | When authors change it |
| --- | --- | --- |
| Major | Fail with an error before execution or dependency installation. Both older and newer incompatible majors are rejected. | Incompatible changes to fields, types, meanings, or defaults. |
| Minor | Emit a warning and continue validating and running the configuration. This applies to any minor mismatch, not just a newer file. | Backward-compatible contract additions. |
| Patch | Ignore for runtime compatibility; a patch-only difference produces no warning. | Increment for every edit to an existing configuration file within the same major/minor. |

For a reader supporting `1.0.0`, `1.0.37` is accepted silently, `1.4.2` emits a
warning and continues, and `0.9.0` or `2.0.0` fails. A minor warning does not
disable other checks: malformed fields, missing required fields, unavailable
dependencies, and unsafe commands still fail normally.

Use three nonnegative decimal components without leading zeroes, a `v` prefix,
prerelease suffix, or build metadata. Missing versions, legacy integers, and
malformed strings fail. OPK does not guess a version or rewrite a file while
loading it. Model and OpChain serialization preserves the full input version.

Advance each edited file from its own current version. For a backward-compatible
addition, a file at `1.1.0` advances to `1.2.0`, with patch reset to zero.
Do not copy the schema's `x-opk-supported-version` into every edited descriptor.
That metadata describes the reader's supported format; file versions record
that file's evolution. A differing minor still produces the warning described
above, and the runtime must implement every attribute the file uses.

Each file has its own patch counter. Start new pipeline presets at `1.0.0`,
new Model descriptors at `2.0.0`, and new OpChains at `3.0.0` for the base role contract or `3.1.0` for the image preprocessing additions. Use `3.2.0` when declaring an input filter.
When editing a command, model path, tensor declaration, dependency lock, or even
an inert annotation, increment that file's patch in the same change; do not
bump unrelated files. A new major or minor contract starts at patch zero and
must include reader/schema changes, tests, and migration documentation. Patch
numbers track file revisions, not OPK releases or model accuracy. Readers do
not compare patch history. For manually authored Pipeline, Model, and OpChain
files, the author owns the bump when changing a versioned descriptor.

Schema directories and resource IDs identify each contract's supported major:
`v1` for pipelines, `v2` for Models, and `v3` for OpChains.
Rebuild native consumers after changing their supported contract or
schemas. Contract families evolve independently.

Model and OpChain schemas
reject unknown top-level fields. Pipeline v1 preserves the existing convention
that extra top-level fields are inert annotations: `alternative-source-*`,
`alternative-sink-*`, and review annotations do not run. Only `pipeline`,
`description`, and optional boolean `loop` configure execution. Do not put
required features or dependency constraints in annotation fields.
`loop` controls the launcher only; applications using the C++ `Pipeline` API
handle end-of-stream themselves.

## Support-script inputs

Support scripts consume the checked-in SDK dependency descriptor for Docker
and LXC setup, FlatBuffers installation, and Python-runtime setup. SDK
generation, release validation, and bundle verification load the complete
descriptor through `load_sdk_config()`, which validates its dependency and
release fields. The SDK descriptor is not a Pipeline, Model, or OpChain
configuration contract, so it does not use their configuration-version
compatibility rules.
Model provisioning through `scripts/download-models.py` validates the Model
schema before downloads, rejects incompatible majors and malformed versions,
and warns for minor mismatches without treating them as errors.

CI/agent configuration and profile JSON files, the clang-tidy baseline, and
`development/ops-python/runtime.json` intentionally have no top-level
configuration version. The NumPy package version inside `runtime.json` remains
an exact dependency lock, not a configuration-format version. Do not add
versioning to these excluded files.

Externally owned formats (Compose, GitHub Actions, VS Code, Dev Containers,
package manifests, and documentation-site inputs) retain their owning tools'
formats. Generated receipts, media, labels, payloads, and local UI state are
not additional authored configuration contracts.

## Framework and SDK compatibility

Configuration validation does not establish model binary compatibility. For
example, an ONNX model's IR/opset and operators must be supported by the
packaged ONNX Runtime, and an ExecuTorch export must match its supported
runtime. Record the export tool, framework version, model format/opset, and
tested OPK release in the model's README or `index.md`. Retest the model when
upgrading those dependencies. The OpChain `runtime` field is a display label;
the inference Op's `id` selects the backend.

Native plugins and embedded Python postprocessors use the runtime and SDK
provided by the same OPK release. A configuration version does not negotiate
native ABI compatibility or install Python packages. For reproducible
deployments, keep the configuration, model artifacts, scripts, and matching
OPK container image or binary release together.

External consumers should start with the Open Perception Kit SDK shipped with their
producer. FlatBuffers wire compatibility, generated payload identity, and
SDK API compatibility are separate checks. Payload IDs derive from qualified
root names; retaining an ID does not by itself guarantee API or semantic
compatibility. See the FrameResults schema compatibility policy beside the schema definitions.
Changing a configuration `version` does not change the SDK or payload identity.

## Validation before execution

`opk-menu` validates the selected pipeline before expanding environment
variables or starting `gst-launch-1.0`, including for dry runs. The C++
`Pipeline::fromJsonFile` and `loadFromJsonFile` APIs use the same validator
before creating GStreamer elements. The contract requires a
nonblank pipeline string or an array of strings containing a nonblank command;
empty array entries are allowed. Embedded NUL bytes in commands are rejected.
The launcher joins array entries with spaces, then tokenizes the command and
expands the supported environment-variable forms.

OpChains are validated when loaded, before binding their Ops. Model descriptors
are validated before their inference backend loads the artifact. These checks
also apply when GStreamer starts an OpChain directly, and when `opkinfer` is
initially inactive. Incompatible major or malformed versions produce a diagnostic
with the file, `/version`, supported version, and migration guidance. Minor
mismatches emit a warning identifying the file and versions. Configuration validation
does not execute models or prove that plugins, artifacts, devices, or outputs
are available; backend setup and a real pipeline run provide that evidence.

Check all JSON files recursively under `config/pipelines`, `config/opchains`,
and `config/models` from the development container:

```bash
opk-ci --config-schema-check
```

The same check is available as `./tools/opk-config-check --root .` after a build.
Validate an external pipeline without executing it:

```bash
./tools/opk-menu -p /path/to/pipeline.json
```

This dry run validates the preset only; referenced OpChains and models are
validated when the pipeline starts.

## Migrating existing configurations

### OpChain format 3.2.0

Box-driven inference controllers can declare an optional `attributes.filter` with
a local Python `script` and an optional JSON `params` object. Relative script paths
resolve from the OpChain file. Advance the descriptor’s own minor version when adding this attribute (for example,
`3.1.0` to `3.2.0`). The reader supports OpChain format `3.2.0`.
Rebuild custom native Op libraries against the matching runtime and generated C++
SDK. This release changes both the OpChain context layout and the FrameResults
payload variant.

### Model and OpChain format 2.0.0

Format 2 introduced the following Model and OpChain changes. Current OpChains
also require the format-3 role migration above. Pipeline presets remain
major **1**. Rebuild custom Op libraries and upgrade the generated SDK and WebUI together.
OPK 0.1.4 also permits only one `opksink` per pipeline, including nested bins.
Remove extra instances or split the pipeline before upgrading; the pipeline
format version does not relax this runtime restriction. See
[browser model editing](../how-to/configure-elements.md#edit-models-from-the-browser).

1. Remove Model `contentType` and set the Model version to `2.0.0`.
2. Replace ROI `contentType` with `sourceOp` naming an earlier producer's explicit
   `instanceId`, or `sourceProducer` naming an external producer. An empty external
   address declares an unconnected input. Configure it with `opkinfer input-bindings`
   or the model UI; it never means full-frame processing or a wildcard.
3. Python `providedOutputs` entries contain only `payloadType`. Replace
   `requiredOutputs` with `requiredInputs`: `inputId`, `payloadType`, and either
   `sourceOp` or `producerId`. Remove semantic `role` fields. Callbacks use
   `context.input_producers` to select the connected producer.
4. Remove `TurnDetector.vadModel`; the immediately preceding compatible VAD
   producer is its input. Set migrated OpChains to `2.0.0`.
5. Replace tracker `content-type` with the `input-producers` JSON array. Embedding
   matching requires `use-embeddings=true` and an explicit `embedding-producer-id`;
   `embedding-space-id` remains a comparison-space constraint. Configure native
   circular markers through `circle-producers`, or choose the browser renderer.
6. Increment the patch of changed pipeline presets. Validate and run them with
   their intended artifacts and inputs before replacing deployed configurations.
7. Supply a nonempty `labelSet` for `KeywordClassificationParser` to identify its
   ordered class vocabulary in categorical results.

See [explicit result inputs](../../arch/explicit-input-connections.md) for addresses,
live changes and saved overlay migration. There is no automatic field-semantic converter.

### Earlier format-1 additions

The following records describe the earlier format-1 evolution. Their features are
included in format 2; the earlier version numbers below apply only to matching
older readers. Migrate Models to `2.0.0` and OpChains through the format-2
changes below and then the format-3 role migration above.

Model reader schema `1.4.0` accepts Float32 `AudioLogMel` inputs.
OpChain reader schema `1.11.0` adds `GenericAudioPreprocess.logMel`, which requires
explicit FFT/window/hop/frequency/
log-offset/layout and normalization settings with matching tensor dimensions.
Rebuild or upgrade readers before adopting it; existing PCM preprocessing retains
its behavior. See the [audio frontend specification](../../arch/audio-log-mel.md)
for the supported numerical contract.

OpChain reader schema `1.10.0` adds `VoiceActivityParser`. Rebuild or upgrade
readers before adopting it. Voice-activity decoding requires explicit activation,
output selection and decision parameters; see the
[voice-activity contract](../../arch/perception.md#voice-activity-results).

OpChain reader schema `1.12.0` adds `TurnDetector.inputWindowSampleCount`,
which lets a turn detector retain overlapping
VAD windows once; omission retains its previous hop-sized window behavior.

OpChain reader schema `1.13.0` adds `KeywordClassificationParser`. It requires
explicit output selection, activation,
confidence threshold and labels. SDK 1.0 also requires a nonempty `labelSet` for
categorical identity. Configure ignored classes as null labels; see
the [keyword contract](../../arch/audio-log-mel.md#model-independent-output-parsers).

`SileroVadParser`, shipped in OPK 0.1.3, remains supported for existing v1
configurations. It retains its `[1,1]` probability input, defaults and producer
identity, and delegates decisions to the shared voice-activity implementation.
New profiles use `VoiceActivityParser`. To migrate an existing Silero
postprocessor, set:

```json
{
  "parser": "VoiceActivityParser",
  "outputTensorIndex": 0,
  "scoreIndex": 0,
  "activation": "none",
  "thresholdOn": 0.6,
  "thresholdOff": 0.45,
  "attackMs": 50,
  "releaseMs": 50
}
```

Preserve any explicitly tuned thresholds and delays; the values above replace
the former defaults when those fields were omitted. Increment the edited file's
patch version and rebuild the runtime. Both checked-in Silero chains use this
configuration, preserving their PCM context, inference cadence and VAD policy.
Migrated results retain the `voiceActivity` content type and model identity; their
producer implementation is now `VoiceActivityParser`.

OpChain reader schema `1.15.0` adds optional `providedOutputs` and `requiredOutputs`
to PythonScript attributes. Each entry declares a fully qualified payload root
and optional role. The runtime's capability interfaces and control messages now
carry typed declarations; rebuild custom Op libraries and upgrade the WebUI
together. Existing role-based ROI configuration remains valid. Files adopting
the new optional declarations should advance their own minor and reset patch.

OpChain reader schema `1.14.0` adds optional `embeddingSpaceId` to
`ObjectEmbeddingParser`. This is an author-declared, versioned comparison-space
identity, not a display name. Omitting it still permits transport, but matching
consumers treat unidentified vectors as unavailable. Upgrade native readers before
using the new attribute; older schemas reject unknown parser attributes. Existing
descriptors adopting it should advance their own minor version and reset patch,
following the per-file version policy. No checked-in embedding-model OpChain
currently requires migration.

SDK 1.0 replaces the tracker's `embedding-content-type` property with optional
`embedding-space-id` and `embedding-producer-id` selectors. Do not copy the old
content-type string as a space ID: declare the actual model/output comparison
contract. See [embedding spaces](../../arch/perception.md#embedding-spaces-and-selection).

Model reader schema `1.2.0` adds Float32 `ImageBgrChw` inputs with
`[1,3,H,W]` shapes. Declare normalization `mean` and `std` in B, G, R
tensor-channel order. OpChain reader schema `1.7.0` adds
`opk-std-ops/PaddleOcrPreprocess`, `PaddleOcrDbDetectionParser`, and
`PaddleOcrRecognitionParser`. Preprocessing requires explicit `mode`
(`detection` or `recognition`) and normalized `paddingValue`; DB detection
requires explicit thresholds and box limits, and recognition requires a local
`dictionaryFile` matching the model's CTC vocabulary.

Rebuild or upgrade native readers and the runtime before adopting these OCR
contracts. Older readers can warn about a minor mismatch and then reject the
new data kind, Op, or parser attributes. Advance each adopting descriptor from
its own minor version and reset its patch; the checked-in OCR models and chain
advance from `1.0.1` to `1.1.0`. File versions follow each file's evolution and
need not equal the reader schema version. Existing configurations need no edits.

OpChain `1.4.0` adds YoloParser `outputFormat: "cornerClassScores"` and
`maxDetections` for `[1,N,4+C]` outputs. Set the OpChain version to `"1.4.0"`
when adopting this format and rebuild or upgrade the runtime. Existing formats
keep their behavior; older runtimes cannot parse the new format. An explicit
`maxDetections` requires `cornerClassScores`; other formats reject it.

OpChain `1.3.0` adds `TurnDetector` and `SmartTurnParser`. Use `"1.3.0"`
for chains adopting either addition and rebuild or upgrade the runtime.
`TurnDetector` follows VAD postprocessing and precedes a single-input PCM model
in an unlooped chain. It prepares padded audio history after VAD silence, with
bounded retries. `SmartTurnParser` publishes model assessments; the application
owns final turn confirmation and silence timeouts. Existing chains remain valid,
with a warning when their minor version differs from the reader's.

OpChain `1.2.0` adds `GenericAudioPreprocess` attributes. For current VAD
postprocessing use `VoiceActivityParser` as described above. Rebuild or upgrade
the runtime before adopting these features. Older
runtimes can reject these additions after warning about the minor mismatch.
Existing video and ONNX thread-tuning chains remain valid at their declared
versions, with a warning if their minor differs from the reader's.
Use an unlooped audio chain; scheduling belongs to `opkinfer`.
`contextSampleCount` optionally prepends retained PCM history; the scheduled
window excludes that context. Silero uses 64 context samples plus 512 fresh
samples and a single `[1,1]` probability output.

Model `1.1.0` adds Float32 `AudioPcm` inputs. Audio models use mono 16 kHz
samples with a positive final sample dimension and singleton leading dimensions.
It also allows Int64 `Value` constants, including ONNX rank-zero inputs. Constants
are stored internally as Float32, so the schema restricts Int64 constants to
integers between -16777216 and 16777216 for exact representation.
Existing image models remain valid; their older minor version may emit a warning.

OpChain `1.1.0` adds optional `intraOpNumThreads` to
`opk-onnx-ops/Inference`. Set the OpChain version to `"1.1.0"` when adopting
the option; omitted values use the runtime's default thread policy. Older runtimes
can reject the new attribute despite warning rather than failing on the minor
version mismatch. Rebuild or upgrade the runtime before using it. See
[ONNX thread tuning](../how-to/performance-measurement.md).

OpChain reader schema `1.6.0` adds optional `interOpNumThreads` to
`opk-onnx-ops/Inference`. Omission or one preserves sequential graph execution;
zero enables parallel execution with an automatic pool, and larger integers
request a parallel pool size. Introducing this new attribute advances the file's
own minor version, for example `1.1.0` to `1.2.0`; tuning an existing thread count
advances only its patch version. Rebuild or upgrade the runtime and validator:
older readers may warn about the minor mismatch and then reject the new
attribute. Existing chains need no edits. See
[ONNX thread tuning](../how-to/performance-measurement.md).

OpChain `1.5.0` adds one preprocessing setting for the whole chain:

```json
"execution": {
  "preprocessing": "gpu"
}
```

Only lowercase `cpu` and `gpu` are valid; omission defaults to `cpu`.
The setting applies to every preprocessing Op. A GPU request fails if any
preprocessing Op cannot support it. Per-Op overrides and inference/postprocessing
execution settings are not supported. Select the inference backend through its
Op ID and matching model descriptor, for example `opk-mlwl-ops/Inference` for MLWL.
GPU preprocessing does not guarantee shared buffers or control MLWL's device.

Existing OpChains need no edits. Descriptors using this field should declare
`"version": "1.5.0"`; rebuild the runtime and validator after the schema update.
Older readers may warn about the minor version, then reject the new field.

OpChain `1.0.2` adds the optional YoloParser `outputFormat` attribute. Existing
OpChains keep the `centerClassScores` behavior when it is omitted. Models that
produce `[1,N,6]` rows containing corner coordinates, confidence, and class ID
must set `"outputFormat": "cornerScoreClass"`.

Earlier pipeline presets had no version, or used the integer `1`. Preserve
their command and options and set `"version": "1.0.0"`. If an external preset used only the C++ loader and
omitted `description`, add a string description as well:

```json
{
  "version": "1.0.0",
  "description": "Minimal video test",
  "pipeline": ["videotestsrc num-buffers=1 !", "fakesink"],
  "loop": false
}
```

Existing model and OpChain files using `"version": 1` must migrate through the field changes above; the resulting versions are
`2.0.0` for Models and `3.0.0` for OpChains. The SDK descriptor is not part of this configuration
version contract: its `version` identifies the SDK packet and packages, not the
descriptor format. For an unversioned
external Model, OpChain, or pipeline descriptor, compare it with the corresponding
schema and checked-in example before adding `version`; the number alone does
not convert old field semantics. There is no automatic major-version converter.
For an incompatible major, use matching readers or perform the documented
field and behavior migration before changing the version number.

After migrating, run the repository checker, dry-run the pipeline, and then run
it with the intended model artifacts and inputs. Keep the original files and
matching runtime available until the migrated pipeline has been verified.

### RetinaFace postprocessing

OpChain reader schema `1.8.0` adds `RetinaFaceParser` with confidence and IoU
thresholds. It emits face boxes in frame pixels. Rebuild native readers before
using the new parser; older readers can warn about a minor mismatch and then
reject it. Existing configurations need no edits.

## Model descriptor 1.3

Model descriptors may specify `runtimeLibrary` for `opk-or-ops/Inference`.
It is a trusted native shared library path resolved beside the descriptor, like
`modelFile`. Existing descriptors may omit it. OR descriptors should use
`"version": "1.3.0"`; earlier readers reject this unknown field. See the
[OR example](../../../development/examples/or-yolo26/README.md) for prototype limits.

## OpChain 1.9: UltraFace raw logits

`UltrafaceParser` accepts optional `scoresAreLogits` (default `false`). Set it
to `true` when the model emits raw logits; the parser applies stable two-class
softmax before SSD decoding and confidence filtering. Existing probability
outputs retain their behavior. Chains adopting this option use version `1.9.0`.
Rebuild the runtime and its embedded configuration schemas before using it;
older readers reject the new attribute.

## OpChain 2.1: audio event classification

OpChain reader schema `2.1.0` adds `AudioEventClassificationParser` and optional
log-mel `spectrum`, `centerPadding`, and `frameCount` attributes. Existing chains
retain power spectra, no waveform padding, and all available frames. Rebuild
native readers and runtime before using the new attributes.

YAMNet uses magnitude spectra, centered reflection, a leading frame prefix, and
sigmoid postprocessing. Its Model descriptor uses `2.0.0` without `contentType`;
its current OpChain uses `3.0.0`. The parser declares typed `Classifications` output and
requires a nonempty `labelSet` identifying the class vocabulary. It emits
categorical classifications with optional scores and class IDs using the existing
SDK 1.0 schema. No additional payload schema change is required.

Optional boolean `log` (default `false`) prints every accepted candidate to stderr
with its model, label, class ID and confidence, independently of the global log level.

## OpChain 2.2: PCM normalization

OpChain schema `2.2.0` adds optional `pcmNormalization` to
`GenericAudioPreprocess`. Existing descriptors retain raw PCM copying. Select
`{ "kind": "window", "epsilon": 1e-10 }` for CREPE-compatible per-window
mean subtraction and sample-standard-deviation scaling with a clamped denominator.
Window normalization requires at least two PCM samples, no retained
context, and cannot be combined with log-mel processing. No payload schema changes
are required.

## OpChain 2.3: pitch postprocessing

OpChain schema `2.3.0` adds `PitchEstimationParser` to `GenericPostprocess`.
Its required attributes explicitly configure the score tensor, activation,
pitch-bin frequency grid, decoder and voicing thresholds. Rebuild native
readers before adopting this parser. Existing opchains keep
their behavior; older readers cannot validate the new parser contract.

## OpChain 2.4: pitch debug logging

OpChain schema `2.4.0` adds optional boolean `log` to `PitchEstimationParser`.
It defaults to false. When enabled, each voiced estimate prints its model,
frequency in Hz and periodicity to stderr, independently of the global log
level. Unvoiced estimates are still published but do not print. Rebuild native
readers before using this attribute; no payload schema changes are required.
