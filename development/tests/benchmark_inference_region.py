# SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Measure one opkinfer boundary, including metadata, excluding packet serialization.

Run in the development container with its GI Python and built plugins. This is
an observation tool, not a performance acceptance gate or target-device baseline.
"""
import argparse
import json
import os
from pathlib import Path
import platform
import statistics
import sys
import time

from pipeline_test_utils import load_gstreamer_plugins, release_pipeline


def check_bus(bus, gst):
    skipped = 0
    while (message := bus.pop()) is not None:
        if message.type == gst.MessageType.QOS:
            skipped += 1
        if message.type not in (gst.MessageType.ERROR, gst.MessageType.WARNING):
            continue
        error, debug = message.parse_error() if message.type == gst.MessageType.ERROR else message.parse_warning()
        source = message.src.get_name() if message.src else "pipeline"
        detail = f"{source}: {error.message}" + (f"; {debug}" if debug else "")
        if message.type == gst.MessageType.ERROR:
            raise RuntimeError(detail)
        print(f"warning: {detail}", file=sys.stderr)
    return skipped


def qos_deadline_ns(next_frame_index, frame_count):
    """Cover the complete upcoming 30 fps range, independent of elapsed run time."""
    return (next_frame_index + frame_count) * 1_000_000_000 // 30


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plugins", type=Path)
    parser.add_argument("opchain", type=Path)
    parser.add_argument("--frames", type=int, default=100)
    parser.add_argument("--repeats", type=int, default=3)
    args = parser.parse_args()
    if args.frames < 1 or args.repeats < 1:
        parser.error("frames and repeats must be positive")
    # Keep native diagnostics out of the machine-readable stdout report too.
    os.environ["OPK_LOG_TARGETS"] = "stderr"
    gst = load_gstreamer_plugins([args.plugins.resolve() / "libopkinfer.so"])
    # Non-live scheduling waits for asynchronous model setup instead of timing startup skips.
    pipeline = gst.parse_launch('appsrc name=source is-live=false format=time '
                                'caps=video/x-raw,format=BGRA,width=640,height=480,framerate=30/1 ! '
                                f'opkinfer name=infer opchain-path="{args.opchain.resolve()}" ! '
                                'appsink name=frames sync=false async=false wait-on-eos=false')
    infer, source, sink = (pipeline.get_by_name(name) for name in ("infer", "source", "frames"))
    pipeline.set_property("auto-flush-bus", False)
    bus = pipeline.get_bus()
    measurements = []
    started = 0

    def before(_pad, _info):
        nonlocal started
        started = time.perf_counter_ns()
        return gst.PadProbeReturn.OK

    def after(_pad, _info):
        measurements.append((time.perf_counter_ns() - started) / 1e6)
        return gst.PadProbeReturn.OK

    infer.get_static_pad("sink").add_probe(gst.PadProbeType.BUFFER, before)
    infer.get_static_pad("src").add_probe(gst.PadProbeType.BUFFER, after)
    index = 0

    def push():
        nonlocal index
        buffer = gst.Buffer.new_allocate(None, 640 * 480 * 4, None)
        buffer.memset(0, 32, buffer.get_size())
        buffer.pts = index * gst.SECOND // 30
        buffer.duration = gst.SECOND // 30
        index += 1
        accepted = source.emit("push-buffer", buffer) == gst.FlowReturn.OK
        sample = sink.emit("try-pull-sample", 30 * gst.SECOND) if accepted else None
        # Drain all messages, including QoS, outside the measured pad interval.
        # An available sample does not imply that no asynchronous error occurred.
        skipped = check_bus(bus, gst)
        if sample is None:
            raise RuntimeError("buffer timeout" if accepted else "buffer rejected")
        return skipped

    try:
        if pipeline.set_state(gst.State.PLAYING) == gst.StateChangeReturn.FAILURE:
            check_bus(bus, gst)
            raise RuntimeError("pipeline startup failed")
        samples = {mode: [] for mode in ("full", "roi", "inactive", "qos-skipped")}
        for _ in range(args.repeats):
            for mode, runs in samples.items():
                infer.set_property("qos-enabled", False)
                infer.set_property("active", mode != "inactive")
                infer.set_property("roi", "null" if mode == "full" else
                                   '{"x":0.25,"y":0.25,"width":0.5,"height":0.5}')
                push()  # Establish the segment before injecting QoS.
                if mode == "qos-skipped":
                    infer.set_property("qos-enabled", True)
                    deadline = qos_deadline_ns(index, args.frames + 5)
                    if not infer.get_static_pad("src").send_event(gst.Event.new_qos(
                            gst.QOSType.UNDERFLOW, 1.0, deadline, 0)):
                        raise RuntimeError("QoS event rejected")
                measurements.clear()
                skipped = 0
                for _ in range(args.frames + 5):
                    skipped += push()
                expected_skips = args.frames + 5 if mode == "qos-skipped" else 0
                if skipped != expected_skips:
                    raise RuntimeError(f"{mode}: expected {expected_skips} QoS skips, observed {skipped}")
                values = sorted(measurements[5:])
                runs.append({"median_ms": statistics.median(values),
                             "p95_ms": values[int(.95 * (len(values) - 1))]})
    finally:
        release_pipeline(pipeline, gst)
    check_bus(bus, gst)
    print(json.dumps({"platform": platform.platform(), "opchain": str(args.opchain),
                      "frames_per_run": args.frames, "runs": samples}, indent=2))


if __name__ == "__main__":
    main()
