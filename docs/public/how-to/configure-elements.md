---
title: Configure GStreamer elements
description: Discover and configure OPK element properties through the standard GStreamer API.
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

# Configure GStreamer elements

OPK elements expose configuration through GObject properties. Any GStreamer
application can use them; no OPK-specific application or control service is
required. This covers properties of existing elements, not changes to pipeline
topology.

## Discover the installed contract

Run these commands in the OPK development container after building:

```sh
export GST_PLUGIN_PATH="$PWD/development/build-active/meson-out${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
gst-inspect-1.0 --version
gst-inspect-1.0 opkinfer
```

Use the same command for `opktracker`, `opkosd`, `opkperformance`, `opkcomm`,
`opksink`, and `opksrc`. Check the plugin **Filename** to ensure you are inspecting
the intended build. The executable is called `gst-inspect-1.0` for GStreamer 1.x,
including 1.26.

The property entries give the type, range or enum, default, read/write flags and
mutation boundary. The descriptions explain restrictions and restart effects.
Applications can obtain the same metadata with `g_object_class_list_properties()`
or Python's `element.list_properties()`. Use `GParamSpec.owner_type` to distinguish
OPK properties from inherited ones; inherited properties retain their upstream
semantics. Read-only diagnostics such as `opkinfer.qos-accepted-events-debug`
cannot be configured.

[GStreamer mutation flags](https://gstreamer.freedesktop.org/documentation/gstreamer/gstparamspec.html)
identify the highest supported state: `GST_PARAM_MUTABLE_READY` allows NULL and
READY, while `GST_PARAM_MUTABLE_PLAYING` also allows PAUSED and PLAYING. OPK
startup-only properties without a mutation flag require NULL. Flags describe
permission, not the cost or success of changing a value. They do not enforce
state restrictions; OPK's property setters use `PropertyGuard` to reject writes
outside the allowed states and report a warning.

Most defaults are fixed. Read back the instance for these resolved defaults:

- Empty `infer-id` on `opkinfer` and `opktracker` resolves to the element's name.
- `opksink.static-files` resolves relative to the plugin installation.
- `opksink.webrtc-stun-server` and `webrtc-turn-server` resolve from the WebRTC
  environment settings described in [opksink](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opksink.md#properties).

Each element has a property reference with defaults, valid choices or examples,
and supported write states:
[opkinfer](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opkinfer.md#properties),
[opktracker](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opktracker.md#properties),
[opkosd](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opkosd.md#properties),
[opkperformance](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opkperformance.md#properties),
[opkcomm](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opkcomm.md#properties),
[opksink](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opksink.md#properties),
[opksrc](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opksrc.md#properties).

## Set startup values

A pipeline string uses the usual `property=value` syntax:

```sh
gst-launch-1.0 videotestsrc ! video/x-raw,format=BGRA ! \
  opkinfer opchain-path=config/models/yolo26n-320/opchain.json ! \
  opktracker iou-threshold=0.4 ! opkosd performance-overlay-enabled=false ! \
  opkcomm file-name=/tmp/results.jsonl ! fakesink
```

The model artifacts must already be downloaded. The equivalent property API in
Python is:

```python
import gi
gi.require_version("Gst", "1.0")
from gi.repository import Gst

Gst.init(None)
infer = Gst.ElementFactory.make("opkinfer", "detector")
if infer is None:
    raise RuntimeError("opkinfer plugin was not found")
infer.set_property("opchain-path", "config/models/yolo26n-320/opchain.json")
print(infer.get_property("opchain-path"))
```

C and C++ callers use `g_object_set()` and `g_object_get()` with the property type
reported by introspection. See the upstream
[element property API](https://gstreamer.freedesktop.org/documentation/application-development/basics/elements.html).
Set initial properties before starting the pipeline. Readback confirms the
configured value; resources such as models and listening sockets are validated
when the element starts. A path being readable as a property does not prove that
startup will succeed, even when inference is disabled with `active=false`.

The former `opkinfer.format` property had no effect and has been removed. Select
video formats through negotiated caps, for example
`videoconvert ! video/x-raw,format=BGRA ! opkinfer ...`. A caps filter constrains
negotiation; `videoconvert` performs conversion when needed.

## Mutation boundaries

| Element | Properties | Supported change and effects |
| --- | --- | --- |
| `opkinfer` | `opchain-path`, `infer-id`, `audio-hop-samples`, `copy-input`, `auto-activate-model-dependencies` | NULL or READY. Returning to READY stops the OpChain and clears audio/QoS state. The next start loads the model and renegotiates media/memory. Identity must remain stable while processing. |
| `opkinfer` | `active`, `qos-enabled` | Live. Changes affect subsequent inference decisions; an execution already in progress can finish. Activation can enable upstream content providers. Disabling `qos-enabled` clears legacy QoS skipping. Use `adaptive-enabled` to control adaptive cadence. |
| `opkinfer` | `adaptive-enabled`, `manual-inference-n` | Live. A positive manual stride takes effect only on video with `adaptive-enabled=true`. Set the manual stride to `0` to restart automatic selection. Read `current-inference-n` for the active stride. |
| `opkinfer` | `target-fps`, `max-inference-n` | NULL or READY. Set the desired raw sink-input rate and the maximum automatic stride. Defaults are 24 FPS and 8. |
| `opktracker` | `input-producers`, `embedding-space-id`, `embedding-producer-id`, `infer-id` | NULL or READY. Restart clears tracking history so identities from different sources cannot mix. |
| `opktracker` | All other writable properties | Live. Each frame takes a synchronized configuration snapshot. Initial Kalman covariance only affects newly created tracks; existing state is retained. See [tracker](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opktracker.md#properties). |
| `opkosd` | `enabled`, `performance-overlay-enabled`, `bg-image` | Live. Drawing uses synchronized flags and background storage. Loading a background is synchronous; a failed load leaves the current background/path unchanged and posts a warning. Empty/null clears it. |
| `opkosd` | `copy-input` | NULL or READY. Video memory/caps must be renegotiated; a pause alone does not rebuild them. |
| `opkperformance` | `enabled`, `show-all-metrics`, `update-interval` | Live. Subsequent measurement/overlay updates use the new values; no pipeline restart. |
| `opkcomm` | All writable properties | Existing live synchronous writer reopen. This can disconnect clients and discard queued records. A failed reopen posts an error and stops affected processing; the requested configuration remains available for correction. See [metadata output](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opkcomm.md#properties). |
| `opksink` | `qos-enabled` | Live. Enables drain lateness feedback and raw video input throughput sampling. |
| `opksink` | All other writable properties | NULL only. Servers, bindings and WebRTC sessions capture these settings at initialization; stop/start disconnects clients. |
| `opksrc` | `ws-port`, `rate` | NULL only. Signaling must restart and the receive/silence PCM output must renegotiate; existing connections are closed. |

With the default settings, writing `manual-inference-n=3` succeeds and
`current-inference-n` stays at `1`. For automatic cadence driven by FPS feedback
from the downstream `opksink`, follow the
[adaptive video inference setup](https://github.com/arm/open-perception-kit/blob/main/docs/arch/elements/opkinfer.md#adaptive-video-inference).

An unsupported-state write is rejected with a bus WARNING naming the property.
Readback stays unchanged. Writes racing a state transition can also be rejected;
wait for the transition to finish before retrying. There is no pending-value
queue. In particular, setting a restricted property while
PLAYING does **not** save it for the next restart.

Serialize configuration and state requests for each element in the application's
control thread. A multi-property `g_object_set()` call is a sequence of individual
sets, not an atomic transaction. For a coordinated change, explicitly stop to the
required boundary, wait for completion with `gst_element_get_state()`, set the
properties, and restart. A PAUSED pipeline does not satisfy a READY or NULL
restriction. Using the pipeline's state API coordinates its elements; changing
an isolated element's state without coordinating its neighbours can break flow.

Monitor the bus for WARNING and ERROR messages and check state-change return
values. Setters return no success status and `notify` alone is not proof of
acceptance. GObject rejects type/range violations through its normal diagnostics;
OPK reports resource failures through the bus. A failed startup must be corrected
by the caller before retrying. OPK does not save or restore working combinations.

## Edit models from the browser

The left panel places **Play/Pause**, **Stop** and the pipeline state above the
model selector, where they remain visible while the model list scrolls. Pause
preserves the loaded OpChains. Stop moves the whole pipeline to READY and keeps
the HTTP and control services available.
Wait for **Stopped**, then choose **Edit Pipeline**. In edit mode, use the **+** buttons
before, between or after models, **Replace**, or the trash button. Drag a model card
or its six-dot handle to reorder; buttons and input controls keep their normal
behavior. Reordering stays within each model group; other elements and branch
connections stay fixed. Editing controls are hidden outside edit mode.

Only one browser session can edit a pipeline at a time. **Edit Pipeline** reports
when another session is editing. Save, Discard, or disconnecting that session
releases the editor. Other sessions can view the pipeline but cannot change its
playback or models while it is being edited. Each pipeline supports one `opksink`;
pipelines containing multiple instances fail to start.

**Save** applies the draft model-list changes to the running server session;
**Discard** cancels the draft without changing the server. Playback is disabled
while drafting; model switches, input connections and dependency information are
hidden. Outside edit mode, switches and input connections can be changed while
playing, paused or stopped. Edit Pipeline is disabled
unless the pipeline is editable; while running, its hover text says “Stop pipeline to edit”.
Changes from another client invalidate an unsaved draft. Save applies edits in order;
if an edit fails, the UI shows the server list and explains that earlier edits may
already have applied.

Add and Replace offer model-local `opchain.json` files under `config/models`
whose referenced model files are installed. Reusable chains under `config/opchains`
are not offered. Removing a model keeps its files. Changes apply to the current
session and do not save a preset. Replacement preserves the stage's activation.
Replace rereads the selected JSON and clears that stage's input connections,
even when selecting the same path. Play then loads a fresh model runtime.
Reordering and connections in other stages are untouched.
Removing a provider or moving it after a consumer is allowed and may disable dependent
functionality. No dependency repair or new dependency validation is performed.

Press Play after editing. You can also replace an OpChain JSON directly on the
pipeline machine while stopped: the next start reads it again, including changes
at the same path. File sources may restart from the beginning.

When running through `opk-menu` or the C++ Runtime, a GStreamer error stops
processing and leaves the editor available for correction while its control
service can remain open. The error appears beside the playback buttons. Correct
the configuration and retry; no working configuration is restored automatically.
An error that prevents the control service from running still ends the run.
`opk-menu` also retains its initial configuration validation before creating the
pipeline, so an invalid startup descriptor must be corrected on the machine.

## Platform validation

The property API is independent of the host OS, but OPK's media, networking and
memory backends still need platform verification. Linux container results on
x86_64 do not establish native Windows or macOS support, nor Raspberry Pi/arm64
hardware behavior. WSL uses the Linux container workflow; macOS container testing
requires a separate host. See [known limitations](https://github.com/arm/open-perception-kit/blob/main/docs/arch/known-limitations.md#models-backends-and-platforms).
