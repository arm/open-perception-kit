<!-- SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Filter detections between two models

From the repository root, launch the video preset with the normal runner.

```sh
./scripts/run.sh filter-demo
```

The original `retinaface-1080x1080-gaze-resnet34` preset runs gaze on every face.
In the filtered preset, RetinaFace writes every detected face to FrameResults. In the same `opkinfer`,
the gaze controller calls [select_faces.py](../../../config/filters/select_faces.py) before cropping. By
default only the face with the highest RetinaFace confidence gets a gaze result
in each frame. In the opksink browser UI, enable **Show excluded detections**
to see the other face boxes.

The [preset OpChain](../../../config/opchains/filter-demo/opchain.json)
specifies the filter on the **second InferenceController**, the input to gaze
estimation. Its entry in `ops` is

```json
{
  "id": "opk-std-ops/controller/InferenceController",
  "instanceId": "opk-std-ops-InferenceController-1",
  "loopId": 2,
  "attributes": {
    "sourceOp": "opk-std-ops-GenericPostprocess-0",
    "filter": {"script": "../../filters/select_faces.py", "params": {"limit": 1}}
  }
}
```

The script path is relative to the OpChain file. Set `limit` to `2` to run gaze
on up to two faces with finite confidence scores. A zero or negative limit selects no faces and skips gaze
inference while the pipeline continues streaming. Remove just the `filter`
attribute to run gaze on every face without invoking Python. Restart the preset
after editing the file.

## Filter tracker input at startup

In a pipeline preset such as `config/pipelines/yolo26n-320.json`, replace the
`opktracker` entry in the `pipeline` array with this string. The tracker then
considers only the highest-confidence detection for association in each frame.

```json
"opktracker name=tracker input-producers=\"[\\\"opkinfer0/opk-std-ops-GenericPostprocess-0\\\"]\" filter-script=\"${OPK_PROJECT_ROOT:-/work}/config/filters/select_faces.py\" filter-params=\"{\\\"limit\\\":1}\" !"
```

`filter-script` is a filesystem path. Use the project-root expression above to
make the path independent of the launch directory. `filter-params` is a JSON
object containing the script's keyword arguments and defaults to `{}`.
Numbers must be finite, including values in nested arrays and objects. A script
or parameter error prevents the tracker from starting.

To change this tracker during playback, click **Add filter** on its **Detection input** row
in the opksink browser UI, or emit `set-detection-filter` on the tracker with
member ID `input`. Both `opkinfer` and `opktracker` expose their eligible member IDs
through the read-only `members-supporting-detection-filter` property. An empty script path in the action disables the callback,
including one loaded at startup.

## Replace the filter while frames are flowing

In the application that owns the running GStreamer pipeline, emit
`set-detection-filter` on the existing `opkinfer`. For this preset,
`opkinfer0` contains both models. The controller ID selects the gaze stage
inside it. In the OPK container, run this in the Python shell that created and
started `pipeline` to select every face scoring at least 0.95.

```python
receiver = pipeline.get_by_name("opkinfer0")
# Discover member IDs after the OpChain has started.
print(receiver.get_property("members-supporting-detection-filter"))
error = receiver.emit(
    "set-detection-filter",
    "opk-std-ops-InferenceController-1",
    "/work/config/filters/filter_by_confidence.py",
    '{"min_confidence":0.95}',
)
if error:
    raise RuntimeError(error)
```

The receiver loads the script and parameters together. The next frame entering
the receiver uses the replacement. To restore the default, emit the same action
with the path to `select_faces.py` and `'{"limit":1}'`. To disable the callback,
pass an empty script path and `'{}'`.

With the standard `./scripts/run.sh` launcher, find `opkinfer0` in the browser’s
**Model selector** and click **Add filter** on its **Detection input** row.
The preset has one eligible member, the gaze controller. For an element with
multiple eligible members, select the member in the dialog. Choose
`filter_by_confidence.py`, enter `0.95` in **min_confidence** and click **Set filter**.
To switch back, choose `select_faces.py` and enter `1` in **limit**. To run gaze
on every incoming face during playback, choose **No filter** and click **Set filter**.
Each update applies to that element and member. An installation error leaves the
previous filter active. An exception from an installed callback while processing
a frame can stop streaming.

An inference member returns to its configured filter when its OpChain reloads.
Reopen **Add filter** after replacing a receiver or reloading its OpChain.
A tracker retains its live update across stop/start until you explicitly change
`filter-script` or `filter-params`.

The script menu lists local Python files in `config/filters/`.
Place additional trusted callbacks there, or set `OPK_FILTER_SCRIPT_DIR` in the
pipeline process to use a different directory. Reopen **Add filter** to refresh the list.
Selecting a script executes its top-level code to discover parameters. Installing
it executes that code again. Keep frame processing inside `filter_candidates`.

A filter can import a sibling Python helper with `from filter_settings import limit`.
Each installed filter loads its own copy of local Python modules. Replacing the
filter reloads those helpers. Standard and third-party libraries are shared.
For dynamic imports of local helpers, use
`importlib.import_module(".filter_settings", __package__)` from the script.

Each receiver takes a policy snapshot per frame. Without a local script, selection
uses C++ only. Every subsequent standard box controller and tracker skips inherited
exclusions. `FilteredDetections` entries retain the producer, payload family,
object IDs and policy revision alongside the original detections.
Previously established tracks follow the tracker’s configured prediction behavior when observations are missing.
In the sink’s browser overlay controls, **Show excluded detections** reveals original
observations and any results already produced. Use client-side overlays on clean video.

## Which fields can the callback read?

Use `item.value` for the generated read-only input record. The current standard
inference and tracker scheduling inputs are box detections. The callback can also
read any other SDK payload already on the same frame, selected by type and producer.
Only detections supplied in `candidates` can be filtered. See the
[input selection rule and gaze/YOLO example](../../../docs/arch/perception.md#detection-exclusions).
For example, a later box-consuming stage can select boxes by a gaze result:

```python
from open_perception_kit.fb.open_perception_kit.metadata.GazeMeasurements import GazeMeasurementsT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetection import BoxDetectionT
from opk_detection_filter import Candidate, CandidateKey, FilterContext

def filter_candidates(
    candidates: tuple[Candidate[BoxDetectionT], ...], context: FilterContext, *,
    gaze_producer: str, min_score: float,
) -> list[CandidateKey]:
    subjects = set()
    for layer in context.payloads(GazeMeasurementsT, producer=gaze_producer):
        for gaze in layer.measurements or ():
            if gaze and gaze.confidence is not None and gaze.confidence >= min_score:
                subjects.add(context.subject_key(gaze))
    return [item.key for item in candidates if item.key in subjects]
```

Read the field definitions under `schemas/perception/metadata/`. Box fields start at
`box_detections.fbs:5`, gaze at `gaze_measurements.fbs:15` and tracks at
`object_tracks.fbs:5`. For Python completion, add `development/ops-python` and
`generated/open_perception_kit/python/src` to the editor's Python analysis paths.
Read fields while the callback is running. Return a list or tuple of unique keys from
its input. Returning every key keeps all eligible objects, and an empty list skips all.
The receiver preserves the original processing order of the selected detections.
