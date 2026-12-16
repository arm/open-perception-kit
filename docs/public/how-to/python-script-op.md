---
sidebar_position: 9
sidebar_label: Python script Op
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


# Run a stateful Python script in an OpChain

Use `opk-python-ops/postprocess/PythonScript` when a trusted Python script needs to inspect
inference output tensors or append schema-defined data to `FrameResults`. The
script runs inside the pipeline process and is loaded once for each Op instance,
so module globals persist between calls.

Python postprocessors are supported when an OPK pipeline runs inside the
official quick-start or deployment container, or from an extracted OPK binary
release on its supported Debian platform. The pipeline host may be native or
may already be running the compatible CPython interpreter supplied by the OPK
environment. The containers supply NumPy, the FlatBuffers runtime, and the
generated Open Perception Kit guest bridge; no Python installation from the development
host is used.

## Developer workflow

Start the standard OPK development environment and enter its shell from the
host:

```bash
./scripts/quick_start.sh
./scripts/enter_cli.sh
```

Build and run Python Op pipelines from that container shell. The container
already provides the locked Python runtime and sets
`OPK_PYTHON_RUNTIME_VENV`; do not create a Python Op virtual environment or
install NumPy and FlatBuffers on the host.

The script is loaded by the native `opk-python-ops` component while the pipeline
is processing frames. A native host causes the component to initialize its
locked interpreter. A Python-hosted GStreamer application instead causes the
component to acquire the GIL and attach its bridge modules to the existing
interpreter; it does not reinitialize or take ownership of that interpreter.

For object selection before downstream inference, see the
[detection filtering example](../../../development/examples/detection-filter/README.md).
It shows a live-editable callback for an inference controller or tracker.

## Configure the Op

In an OpChain with version `3.0.0`, explicitly select `postprocess` when the script
produces the stage result, or `intermediate-process` when another postprocessor follows.
For a terminal script:

```json
{
  "id": "opk-python-ops/postprocess/PythonScript",
  "instanceId": "python-classifier",
  "attributes": {
    "script": "scripts/process.py",
    "pythonPaths": ["scripts/modules"]
  }
}
```

Absolute `script` and `pythonPaths` values are used unchanged. Relative values
resolve from the directory containing the inference operation's `modelDescriptor`.
An OpChain with model descriptors in multiple directories must use absolute Python
paths to avoid an ambiguous model-relative base. Restart the pipeline after
changing a script.
`instanceId` is optional, but assigning one gives payloads a stable producer
identity even if the operation order changes.

OpChain format `3.0.0` supports payload-only `providedOutputs` and named
`requiredInputs`. An output declares `payloadType`, for example
`open_perception_kit.metadata.BoxDetections`. An input also declares `inputId`
and optionally `sourceOp` (an earlier Op's `instanceId`) or `producerId` (a concrete
external producer). An omitted or empty external address is unconnected. Only declare outputs the
script actually publishes. Declarations are never inferred from script or model names.

The read-only `context.input_producers` mapping resolves each declared input ID
to its producer ID for the current frame. Select payloads by their SDK type and
`payload.layer.producer.instanceId == context.input_producers["input"]`.
An empty address selects nothing. External bindings can change through the
model UI or `opkinfer input-bindings`; local references remain authored connections.
See [explicit inputs](../../arch/explicit-input-connections.md).

Place the operation after inference to receive output tensors. It may also be
used elsewhere in the chain, in which case `tensors` is empty when no inference
outputs are available. A PythonScript operation may be the terminal
postprocessor for an inference stage when it appends all required FrameResults
itself. Use `opk-python-ops/intermediate-process/PythonScript` before `opk-std-ops/postprocess/GenericPostprocess` when Python
and native postprocessing both need the same inference outputs.

## Implement the script

```python
import numpy

from open_perception_kit.guest import Envelope
from opk_python_ops import Context, Tensor, python_script


frame_count = 0


@python_script
def process(env: Envelope, tensors: tuple[Tensor, ...], context: Context) -> None:
    global frame_count
    frame_count += 1

    if tensors:
        output = tensors[0]
        values = output.array
        if output.quantized:
            values = (values.astype(numpy.float32) - output.zero_point) * output.scale

        print(frame_count, output.index, output.name, values.shape, values.dtype)
```

The `python_script` decorator returns the original function unchanged and gives
IDEs and type checkers the reusable `ProcessCallback` contract. The decorated
`process` function must accept the envelope, tensor tuple, and call-scoped
context and return `None`. Existing FrameResults payloads are read-only bridge
proxies. Use `env.add(...)` with the generated object API to append new payloads,
following the same pattern as a generated Open Perception Kit consumer.

`context.producer_info` contains the generated `ProducerInfoT` for the current
Python Op. Attach it to the `LayerInfoT` of payloads created by the script:

```python
layer = LayerInfoT(
    model="example-model",
    producer=context.producer_info,
)
```

The producer records the runtime instance ID, the
`opk-python-ops/PythonScript` component, and the script filename. The context
property is read-only. Do not mutate its producer object; use it while
constructing payloads for the current invocation.

Spatial postprocessors can read `context.image`, an immutable mapping of the
actual preprocessing geometry, or `None` when no image geometry is available.
Its integer fields are `width`, `height` (crop pixels), `crop_x`, `crop_y`,
`frame_id`, `frame_width`, `frame_height`, `model_width`, `model_height`, and
`letterbox_left`, `letterbox_right`, `letterbox_top`, `letterbox_bottom` (model
pixels). Undo model padding/resize before constructing crop-local coordinates;
use the frame and crop fields to construct the generated `ImageSpaceT`.
The mapping is a snapshot for this invocation, not the configured ROI: cascade
intersections may be smaller. OPK does not automatically transform arbitrary
custom or opaque Python payloads.

For image `ClassificationT` and `PersonPresenceT` results, set `observedImage`
from the actual image being assessed, independently of `subjectId` and producer
metadata. For results computed from the current inference tensors:

```python
from open_perception_kit.fb.open_perception_kit.metadata.ImageSpace import ImageSpaceT

image = context.image
observed_image = None if image is None else ImageSpaceT(
    frameId=image["frame_id"], width=image["frame_width"], height=image["frame_height"],
    originX=image["crop_x"], originY=image["crop_y"],
    extentWidth=image["width"], extentHeight=image["height"],
)
# Pass observedImage=observed_image when constructing the generated result item.
```

Absence means unknown/not applicable, never full-frame. Cached results retain
their original coverage. If assessing another input source rather than the current
tensors, use that input's actual image basis, not `context.image`.
Publish cropped `PersonPresenceT` items in `ScopedPersonPresencesT`, never also in
`PersonPresencesT`: old SDK readers must skip scoped decisions, not reinterpret
crop-negative as scene-negative. Every scoped item requires valid coverage.
Use `PersonPresencesT` only for verified full-frame decisions when retaining legacy
bindings. Producer-only callbacks still use `context.producer`; neither an element
alias nor the controller's configured ROI determines the assessed area.

## Tensor contract

Each `opk_python_ops.Tensor` provides:

- `index`: output position in the model
- `name`: model output name when an upstream inference Op is available
- `array`: C-contiguous, read-only NumPy array over the backend output memory
- `scale` and `zero_point`: quantization parameters
- `quantized`: whether integer dequantization applies

The arrays support `uint8`, `int8`, `float16`, `float32`, and `int64` outputs.
They are zero-copy views valid only while `process` is running. This is a hard
lifetime boundary, not a recommendation: never retain the array, the envelope,
or bridge-backed payload proxies in module state. Retain a tensor value only by
making an explicit copy:

```python
saved_output = tensors[0].array.copy()
```

When constructing a new Python-owned box result, preserve its `space` and
`units`. Copy nested bridge-backed values into generated object-API types such
as `ImageSpaceT` before passing the result to `env.add`: scoped proxies do not
implement the Python serializer's `Pack` method. The checked-in
`development/tests/python_guest/scale_boxes.py` demonstrates this copy.

Python cannot invalidate a retained NumPy view after the call. Such a view may
observe memory reused by the next inference and eventually become unsafe.

## Run the checked-in BlazeFace demonstration

The checked-in `development/examples/byom-blazeface` example uses
`opk-python-ops/postprocess/PythonScript` after ONNX inference for model-specific
postprocessing. Build with Python operations enabled, then run it from the
official development container:

```bash
OPK_PYTHON_OPS=enabled ./scripts/build.sh debug true
cd development/examples/byom-blazeface
python3 run.py
```

Its `opchain.json` and `postprocess.py` show the supported integration pattern.

To inspect tensors at an editor breakpoint in the running callback, follow
[Debug Python Scripts with Breakpoints](python-breakpoint-debugging.md).

## Failure behavior

OPK loads and validates the script while configuring the OpChain, before the
pipeline starts processing frames:

1. The `script` file and every configured `pythonPaths` directory must exist.
2. OPK compiles the complete script. Invalid Python syntax fails configuration
   with the script path, line number, offending source line, and `SyntaxError`
   details supplied by Python.
3. OPK evaluates the module once. Missing imports and exceptions raised by
   module-level code fail configuration with a Python traceback.
4. The loaded module must define a callable `process` that accepts three
   positional arguments. Missing or incompatible callbacks fail configuration
   before streaming begins.

Any configuration failure prevents the pipeline from starting. The native
launcher or container log first reports the detailed Python or OpChain error,
then GStreamer reports that the OpChain could not be set up.

During streaming, each invocation must complete successfully and return
`None`. An uncaught Python exception produces a runtime error containing the
script path and complete Python traceback. Returning another value also fails
the invocation, with an error stating that `process(env, tensors, context)`
must return `None`. In either case, OPK aborts the current OpChain execution,
posts a GStreamer element error, and stops the pipeline instead of silently
dropping the affected frame or continuing with the next one. Catch and handle
an exception inside the script only when continuing is intentional and safe.

Detailed errors are currently available in the native launcher or container
logs. The WebUI does not display Python tracebacks; it may only show the visible
effect of the failed pipeline, such as a frozen or disconnected stream.

## State and deployment

`context.inputs_invalidated` is a read-only boolean snapshot for this invocation.
In video processing, it is true when this Op's inputs or image basis have been invalidated since its
last successful call, even if producer IDs and local image geometry are unchanged.
Repeated invalidations coalesce. Inactive/QoS/device skips and uninvoked Ops in
empty or interrupted loops retain the notification. A successful callback returning
`None` acknowledges it; exceptions, invalid return values and wrapper failures do
not. In crop loops only the first successful call receives the pending notification.

The script owns its state: OPK neither reloads modules nor clears their globals.
Clear dependent caches before reusing or publishing cached observations, for example:

```python
observations = []


@python_script
def process(env: Envelope, tensors: tuple[Tensor, ...], context: Context) -> None:
    if context.inputs_invalidated:
        observations.clear()
    # Consume this invocation's inputs before publishing accumulated results.
```

Invalidation follows [declared dependencies and image stages](../../arch/explicit-input-connections.md#image-state-invalidation),
not script names. Unrelated pre-controller callbacks keep their state on a local
ROI change; source-basis changes invalidate them too. This notification is separate
from the ONNX backend's acknowledgement of a successful recurrent-feedback reset.

Audio callbacks snapshot input bindings but do not receive this video input-change
notification guarantee. Stateful audio scripts must compare
`dict(context.input_producers)` with their previous copied mapping and clear
dependent state when it changes. Retain the copy, not the call-scoped mapping.

### Advanced custom Linux environments

Normal quick-start users do not run `scripts/setup-python-ops-runtime.sh`. OPK
Docker builds use this initializer to assemble the locked runtime consistently.
Run it manually only when maintaining a custom OPK Linux image or reproducing
the image setup in another supported Linux environment.

The runtime requires:

- a compatible CPython interpreter with `venv` support
- Python development headers when building the native Python operation
- the architecture-specific NumPy wheel locked in
  `development/ops-python/runtime.json`
- the FlatBuffers Python runtime locked in `tools/perception/sdk.json`
- the generated Open Perception Kit Python package when scripts import `open_perception_kit`

The native `opk_python_ops` module is produced by the OPK native build; it is
not installed by pip or by this initializer. Installing the Python dependencies
alone does not create a supported standalone Python execution environment.

To create the locked runtime in such a Linux environment, run:

```bash
./scripts/setup-python-ops-runtime.sh \
  --venv .venv-python-ops \
  --perception-sdk generated/open_perception_kit/python
export OPK_PYTHON_RUNTIME_VENV="$PWD/.venv-python-ops"
```

The initializer selects the architecture-specific NumPy wheel from
`development/ops-python/runtime.json`, selects the FlatBuffers wheel from
`tools/perception/sdk.json`, verifies their checksums through pip, installs the
generated Open Perception Kit Python package when requested, and validates the installed
versions. It does not support a native macOS or Windows developer workflow.

- Module globals persist for the lifetime of the OpChain and reset when the
  pipeline recreates it. In a looped OpChain, state advances once per Op
  invocation rather than once per input frame.
- Imported helper modules use Python's process-wide `sys.modules` cache. Keep
  isolated mutable state in the main script module.
- Scripts are not sandboxed. They can access the process, filesystem, network,
  and imported native modules. A slow script blocks the streaming thread.
- Build with `-Dpython_ops=enabled`, or set `OPK_PYTHON_OPS=enabled` when using
  `scripts/build.sh`. Run the resulting pipeline inside an official OPK
  container or with the matching extracted OPK binary release on Debian Trixie.
  A Python-hosted GStreamer application must use the compatible CPython runtime
  and locked dependencies from that same environment. Other deployment
  platforms are not part of the current support contract.
