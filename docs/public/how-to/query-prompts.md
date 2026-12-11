<!-- SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Text and visual category prompts

The native prompt path supports text category groups (`TPRM`) and owned RGB
reference groups (`VPRM`) alongside the existing MobileSAM box protocol (`BPRM`).
Set `opkprompt formats=TPRM` or `formats=VPRM` to enable the required ingress
format. The downstream operation must independently accept that format and the
explicit inference/source destination. The default ingress format is BPRM.

To switch between formats in one running pipeline, set `opkprompt`'s `formats`
property to `TPRM,VPRM` and load the [combined YOLO-E OpChain](../../../config/models/yoloe-v8s-onnx/opchain-combined.json)
in `opkinfer`. Submit one format per revision to the same detector instance
(`yoloe`). The selected encoder prepares the revision once. Subsequent frames
reuse its conditioning until the prompt changes.

Submit generated FlatBuffers packets in the existing `opk-prompt-command-v1`
`submit` event with `session-id` and a `GBytes` payload. The ingress owns the decoded
bytes before acknowledging success. Caller storage can then be released. Cancel
uses the active request ID and exact revision; `end-session` removes future
pairing. Already-paired buffers keep their immutable old request identity.

Text groups contain unique caller-owned group IDs and UTF-8 category descriptions.
Before accepting a YOLO-E text edit, the bound model tokenizer checks each
description against its 75 content-token limit. A rejected edit keeps the
previous revision active, and the caller can submit a corrected replacement.
Visual groups reference an owned table of complete upright, unmirrored RGB8 images
and normalized boxes in those references. They do not refer to target-frame IDs,
URLs or retained preview frames. Invalid packets leave the previous active request
unchanged. The semantic bounds are declared in `QueryPromptInputs.h` and advertised
by `opkprompt capabilities`; BPRM retains its 4096-byte limit.

Results use `PromptAssociation.matches` to connect produced object IDs to the
original group IDs. Multiple objects may match one group. A valid zero-detection
result has an empty match list; missing or failed prompts produce no query
association. Do not interpret model query indices as global class IDs.

For the real native example, locally materialized model files, exact numerical
contracts and qualification boundaries, see the
[YOLO-E integration instructions](../../../config/models/yoloe-v8s-onnx/README.md).
The example exercises actual ingress, learned preparation, inference, group
mapping, cancel and session end.

## Switch prompt types in the DebugUI

Follow the model guide's materialization steps, including packaging into
`.cache/yoloe-model`. In the same development-container shell, set `image` to
a local JPEG containing an object you can describe and select. The repeated
image is the live target. The visual editor makes a separate frozen reference.

```sh
image=target.jpg
gst-launch-1.0 -e filesrc location="$image" ! jpegdec ! imagefreeze is-live=true ! \
  videoscale ! video/x-raw,width=640,height=480,framerate=2/1 ! videoconvert ! video/x-raw,format=BGRA ! \
  opkprompt name=prompts destination-element=query inference-instance=yoloe formats=TPRM,VPRM ! \
  opkinfer name=query opchain-path=.cache/yoloe-model/opchain-combined.json ! \
  opkcomm method=websocket endpoint=/ws ! opksink static-files="$PWD/development/web/content"
```

1. Open the OPK browser URL printed by the checkout and expand **Model Prompting** on the YOLO-E
   card. Choose **Text categories**, enter one description per line, then **Apply**.
2. Choose **Video snapshot**, select **Take snapshot**, and use **Draw box** or
   the coordinate fields to mark one object in the frozen image. Select **Apply**
   to replace the text revision. Taking another snapshot starts a new selection.
3. Switch back to **Text categories** and apply a revised list. **Clear prompt**
   ends future pairing. The chain keeps forwarding video.

Changing editor or editing a draft leaves the accepted prompt active until
another revision is accepted. Snapshot pixels come from the decoded video and
exclude browser overlays. The editor sends the full RGB8 reference and its
normalized box. A successful model invocation can have zero detections.
