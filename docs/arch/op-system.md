---
sidebar_position: 12
sidebar_label: Op System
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


# Op System

The Op system is the modular execution framework used by `opkinfer`. It defines
how processing units are configured, loaded, assembled into OpChains, and run for
each media-driven processing step.

At a high level:

- An `Op` is a small processing unit with a defined lifecycle.
- An `OpChain` is an ordered micropipeline built from Ops.
- `opkinfer` is the GStreamer element that hosts and executes an OpChain for each buffer or processing event.

## Architectural Position

The system has two layers. GStreamer handles media transport and scheduling,
while OpChains handle the OPK processing logic.

```text
v4l2src -> videoconvert -> opkinfer -> autovideosink
```

Inside `opkinfer`, a typical OpChain may look like this:

```text
InferenceController
  -> GenericImagePreprocess
  -> Inference
  -> GenericPostprocess
```

The internal chain is decoupled from GStreamer mechanics. It operates on an
`OpChainContext` and domain-specific data structures, so the same processing
model can be reused outside a live GStreamer pipeline.

## Runtime Flow

At runtime:

1. A JSON descriptor defines the OpChain.
2. Required Op implementations are loaded from shared libraries.
3. Op instances are created and configured.
4. The chain is bound so Ops can resolve inter-Op dependencies.
5. `opkinfer` invokes `OpChain::execute()` for each processing step.
6. Each Op processes the shared `OpChainContext` sequentially.

Execution is ordered and deterministic for a given descriptor and input state.

## Buffered stages

An Op can implement `OpInterfaceBufferedStage` when one input delivery may
produce zero, one, or several outputs. This capability is supported only in
unlooped chains; binding rejects a chain that combines it with `loopId`.

The Op's regular `process(context)` ingests the current input and returns
`Continue` without publishing an output. It must copy anything it retains into
owned storage. The chain clears the current output tensor count, then calls
`drainOutput(context)` while `hasReadyOutput()` is true. Each drain must publish
exactly one output, restore its corresponding metadata, and return `Continue`.
The chain runs all downstream Ops before draining another output. Operations
before the buffered stage are not rerun. A stage with no ready output stops
downstream execution for that delivery.

The same rule applies recursively when downstream Ops include another buffered
stage. This prevents duplicate input ingestion and ensures that downstream
consumers use each borrowed output before its producer overwrites the storage.
An error from ingestion, draining, or downstream execution is propagated to the
caller. A ready stage returning a non-`Continue` signal from its drain is an error.

After the upstream source has fully drained, the host calls
`OpChain::finishBufferedStages(context)`. It signals `finishInput()` and drains
each stage in order, finishing downstream stages only after all upstream output
has reached them. The result reports whether any buffered output was drained.
Repeated finishing is a no-op. New input after finishing requires
`resetBufferedStages()`, which discards retained input and clears EOS state.
After a failed finish, reset is also required before feeding a new stream.

This is a runtime capability, not a new descriptor setting. The host must supply
the context and connect EOS/reset notifications explicitly. For streaming audio,
`opkinfer` finishes buffered stages after draining the frontend and attaches their
final results to the same zero-duration EOS carrier. Audio resets also reset all
buffered stages. Other hosts must connect these hooks themselves. Chains without
buffered stages retain the existing loop and execution behavior. The `buffered_opchain_tests` suite exercises the contract
with small test Ops, including cascaded buffers and EOS tails.

## Core Contracts

### Op

`opk::Op` is the abstract base class for processing units in an OpChain. Each Op
uses the same lifecycle:

- `configure(attributes)` initializes the Op from JSON configuration.
- `bind(index, ops)` lets the Op inspect the chain and establish dependencies.
- `process(opChainContext)` runs the Op for a single execution step.

Ops should stay focused on one responsibility, such as preprocessing, inference,
postprocessing, or orchestration.

### OpChain

`opk::OpChain` is an ordered collection of Ops. It can be constructed from an
in-memory `OpChainDescriptor` or from a JSON file. After construction,
`bind()` resolves dependencies and `execute(opChainContext)` runs the chain in
order.

### OpChainContext

`opk::OpChainContext` is transient state for one execution step. It carries the
shared runtime data needed by Ops, including tensor references and intermediate
values. Persistent output is appended to the `FrameResults` instance referenced
by the context rather than stored as transient context state. See
[OpChain Context](op-chain-context.md).

### OpChainDescriptor

`opk::OpChainDescriptor` is the declarative representation loaded from JSON. Each
Op entry can provide:

- `id`: library and Op identifier used for dynamic loading.
- `loopId`: optional repeated-execution group identifier.
- `attributes`: Op-specific configuration.

The exact `<library>/Inference` operation name is the OpChain inference
extension contract. Its only attribute is the required filesystem path
`modelDescriptor`. Relative paths resolve from the OpChain descriptor directory;
absolute paths are used unchanged. The loader preserves path components rather
than lexically normalizing them, so filesystem symlink and parent-traversal
semantics remain intact. Differently named Ops remain custom and keep open
attributes.

This keeps composition and model changes in configuration instead of requiring a
rebuild. A non-zero `loopId` forms one contiguous group of at least two Ops and
may not reappear later in the chain. The scheduler executes the group's first Op
once, then repeats the remaining Ops until one of them breaks the loop. A built-in
stage is either entirely unlooped or assigns the same non-zero `loopId` to its
controller, preprocess, inference, optional custom Ops, and final postprocess. In
the looped form, InferenceController starts the group. A controller declaring
`sourceOp` or `sourceProducer` requires the looped form, including an unconnected input.

The optional `opk-python-ops/PythonScript` operation loads a Python module once
and calls `process(env, tensors, context)` on each execution. The call-scoped
context provides producer identity for payloads created by the script. Absolute
`script` and `pythonPaths` values are used unchanged. Relative values resolve
from the directory containing the inference operation's `modelDescriptor`. An
OpChain whose model descriptors occupy multiple directories must use absolute
Python paths. It is a generic hook: before inference it receives an empty tensor
tuple, while after inference it receives the latest output tensors as read-only
NumPy views. The views are zero-copy and valid only for the duration of the call.
The operation is supported by native and Python-hosted pipelines in the official
OPK containers and by extracted OPK binary releases on Debian Trixie. A native
host initializes the configured interpreter while a Python host must already use the
compatible interpreter and the operation attaches its modules without assuming
interpreter ownership. Containers use their locked virtual environment;
binary releases use the system CPython interpreter and package-relative
locked Python dependencies.

## Inference and Postprocessing Interfaces

Some Ops expose narrower contracts used by inference and postprocessing code:

- `OpInterfaceInference` exposes tensor memory and model metadata to inference backends.
- `OpInterfacePostprocessor::getProvidedOutputs()` declares SDK result roots as
  `OutputCapability` values derived from generated traits.
- `OpInterfaceResultConsumer::getRequiredInputs()` declares named typed input
  sockets and concrete source references. Local `sourceOp` references must point
  to earlier compatible producers. External inputs are exposed for explicit
  binding; an empty address is unconnected. Declarations describe capability,
  not per-frame execution.

These interfaces keep backend execution and result interpretation separate from
concrete Op implementations.

A new inference library that uses `<library>/Inference` must implement
`OpInterfaceInference` and consume the shared `modelDescriptor` contract. The
descriptor validator intentionally does not enumerate backend libraries or load
plugins; missing factories, interface mismatches, artifacts, and backend
compatibility are runtime errors.

## Loading and Extension

`opk::OpRef` owns dynamically loaded Ops. It loads the shared library, resolves
factory functions, creates the Op instance, and destroys it safely when the chain
is torn down.

Ops are grouped into shared libraries by backend or functional domain. This keeps
backend dependencies isolated, keeps the core runtime backend-agnostic, and lets
new Ops be added without recompiling the core framework.

Release packages install Op modules beside OPK's private libraries in
`lib/opk`; the private library RUNPATH lets the existing bare module names
resolve without `LD_LIBRARY_PATH`. Both architecture packages contain the
standard and ONNX operation modules plus the experimental ExecuTorch operation
module.

Checked-in Op implementations live under `development/ops-*`, including standard
orchestration Ops and backend-specific inference Ops. Treat that tree as the
source of truth for the current implementation set.
