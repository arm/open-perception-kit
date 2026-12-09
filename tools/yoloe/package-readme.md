<!-- SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# YOLO-E v8s promptable segmentation

Use these exported ONNX graphs with an OPK runtime that provides the Python,
ONNX and standard Ops. From this directory, run the OPK `query-prompts` example
with a target image and either text categories or a reference image with a
normalized box:

```sh
query-prompts . target.jpg text person bus
query-prompts . target.jpg visual reference.jpg 0.05 0.35 0.30 0.85
query-prompts . target.jpg combined person reference.jpg 0.05 0.35 0.30 0.85
```

The [text chain](opchain.json) and [visual chain](opchain-visual.json)
each bind one prompt encoder. The [combined chain](opchain-combined.json)
accepts either format across successive revisions. The [export report](export-report.record)
lists graph hashes and tensor contracts.

This is an opt-in prototype. Redistribution review remains open. The YOLO-E
source and checkpoint identify AGPL-3.0. See the bundled [MobileCLIP checkpoint
notice](LICENSE.mobileclip) and [tokenizer notices](scripts/LICENSE.open_clip).
