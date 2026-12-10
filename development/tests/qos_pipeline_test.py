#!/usr/bin/env python3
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

"""Verify QoS feedback, inference skipping, recovery, and state reset."""

from __future__ import annotations

from bisect import bisect_left
from contextlib import ExitStack
import csv
import ctypes
import gc
from itertools import groupby
import json
from pathlib import Path
import queue
import sys
import tempfile
import threading
import time
import unittest
from typing import Any

from opksink_configured_ports_test import PORT_PROPERTIES, reserve_ports
from pipeline_test_utils import (
    load_gstreamer_plugins,
    release_pipeline,
    write_test_opchain,
)

# Meson passes the test-only Delay Op first. OpChain loads that shared module through
# its plugin ABI; it is not a GStreamer plugin and must not be given to load_file().
DELAY_OP_PATH = Path(sys.argv[1]).resolve()
COMPARE = "--compare" in sys.argv[2:]
GST_PLUGIN_PATHS = [
    Path(argument).resolve() for argument in sys.argv[2:] if argument != "--compare"
]


class DelayOpController:
    """Control the test-only Delay Op without adding hooks to production code."""

    def __init__(self, path: Path) -> None:
        self._library = ctypes.CDLL(str(path))
        self._library.opk_test_qos_delay_create_handle.argtypes = []
        self._library.opk_test_qos_delay_create_handle.restype = ctypes.c_void_p
        self._library.opk_test_qos_delay_destroy_handle.argtypes = [ctypes.c_void_p]
        self._library.opk_test_qos_delay_set_milliseconds.argtypes = [
            ctypes.c_void_p,
            ctypes.c_uint64
        ]
        self._library.opk_test_qos_delay_set_milliseconds.restype = ctypes.c_bool
        self._library.opk_test_qos_delay_completed_executions.argtypes = [ctypes.c_void_p]
        self._library.opk_test_qos_delay_completed_executions.restype = ctypes.c_uint64
        self._library.opk_test_qos_delay_block_next_process.argtypes = [
            ctypes.c_void_p
        ]
        self._library.opk_test_qos_delay_block_next_process.restype = ctypes.c_bool
        self._library.opk_test_qos_delay_wait_until_blocked.argtypes = [
            ctypes.c_void_p,
            ctypes.c_uint64
        ]
        self._library.opk_test_qos_delay_wait_until_blocked.restype = ctypes.c_bool
        self._library.opk_test_qos_delay_release_process.argtypes = [
            ctypes.c_void_p
        ]
        self._library.opk_test_qos_delay_release_process.restype = ctypes.c_bool
        self.handle = self._library.opk_test_qos_delay_create_handle()
        if not self.handle:
            raise AssertionError("Delay Op control handle could not be created")

    def __enter__(self) -> DelayOpController:
        return self

    def __exit__(self, _type: object, _value: object, _traceback: object) -> None:
        self.close()

    def close(self) -> None:
        if self.handle:
            self._library.opk_test_qos_delay_destroy_handle(self.handle)
            self.handle = None

    def set_delay(self, milliseconds: int) -> None:
        if not self._library.opk_test_qos_delay_set_milliseconds(
            self.handle, milliseconds
        ):
            raise AssertionError("Delay Op instance is not available")

    def completed_executions(self) -> int:
        return self._library.opk_test_qos_delay_completed_executions(self.handle)

    def block_next_process(self) -> None:
        if not self._library.opk_test_qos_delay_block_next_process(
            self.handle
        ):
            raise AssertionError("Delay Op instance is not available")

    def wait_until_blocked(self, timeout_milliseconds: int = 1000) -> bool:
        return bool(
            self._library.opk_test_qos_delay_wait_until_blocked(
                self.handle, timeout_milliseconds
            )
        )

    def release_process(self) -> None:
        if not self._library.opk_test_qos_delay_release_process(
            self.handle
        ):
            raise AssertionError("Delay Op instance is not available")


class EventFlowMonitor:
    """Observe QoS events and buffers crossing the inference element."""

    def __init__(
        self, source_element: Any, infer_element: Any, gst: Any, gobject: Any
    ) -> None:
        self._source_element = source_element
        self._gst = gst
        self._gobject = gobject
        self._buffer_forwarded = threading.Event()
        self._qos_event_received = threading.Event()
        self.forwarded_qos_events = 0
        self.received_qos_events = 0
        self.infer_has_frame_results_meta = False
        self._probes = []

        # Events counted here escaped every opkinfer instance. An enabled, active
        # instance should consume QoS before it reaches this upstream source pad.
        source_pad = source_element.get_static_pad("src")
        self._probes.append(
            (
                source_pad,
                source_pad.add_probe(
                    gst.PadProbeType.EVENT_UPSTREAM,
                    self._observe_upstream_event,
                    None,
                ),
            )
        )
        # Observe opkinfer directly: downstream elements retain their default QoS
        # behavior and may legitimately drop the buffer later.
        infer_pad = infer_element.get_static_pad("src")
        self._probes.append(
            (
                infer_pad,
                infer_pad.add_probe(
                    gst.PadProbeType.BUFFER, self._observe_infer_buffer, None
                ),
            )
        )
        self._probes.append(
            (
                infer_pad,
                infer_pad.add_probe(
                    gst.PadProbeType.EVENT_UPSTREAM,
                    self._observe_infer_upstream_event,
                    None,
                ),
            )
        )

    def close(self) -> None:
        for pad, probe_id in self._probes:
            pad.remove_probe(probe_id)
        self._probes.clear()
        self._source_element = None

    def _observe_upstream_event(
        self, _pad: Any, info: Any, _data: Any
    ) -> Any:
        event = info.get_event()
        if event is not None and event.type == self._gst.EventType.QOS:
            self.forwarded_qos_events += 1
        return self._gst.PadProbeReturn.OK

    def _observe_infer_buffer(
        self, _pad: Any, info: Any, _data: Any
    ) -> Any:
        # FrameResultsMeta is registered when the pipeline starts processing, so its
        # GObject type cannot be resolved when this monitor is constructed.
        frame_results_meta_api = self._gobject.type_from_name(
            "com_arm_opk_meta_FrameResultsAPI_v2"
        )
        buffer = info.get_buffer()
        self.infer_has_frame_results_meta = bool(
            frame_results_meta_api
            and buffer is not None
            and buffer.get_meta(frame_results_meta_api) is not None
        )
        self._buffer_forwarded.set()
        return self._gst.PadProbeReturn.OK

    def _observe_infer_upstream_event(
        self, _pad: Any, info: Any, _data: Any
    ) -> Any:
        event = info.get_event()
        if event is not None and event.type == self._gst.EventType.QOS:
            self.received_qos_events += 1
            self._qos_event_received.set()
        return self._gst.PadProbeReturn.OK

    def wait_for_qos_event(self, timeout_seconds: float = 1.0) -> bool:
        return self._qos_event_received.wait(timeout_seconds)

    def enqueue_buffer(self, pts: int) -> None:
        buffer = self._gst.Buffer.new_allocate(None, 16 * 16 * 4, None)
        buffer.pts = pts
        buffer.duration = self._gst.SECOND // 30
        if (
            self._source_element.emit("push-buffer", buffer)
            != self._gst.FlowReturn.OK
        ):
            raise AssertionError("appsrc did not accept the video frame")

    def push_buffer(self, pts: int) -> None:
        self._buffer_forwarded.clear()
        self.infer_has_frame_results_meta = False
        self.enqueue_buffer(pts)
        if not self._buffer_forwarded.wait(1):
            raise AssertionError("opkinfer did not forward the video frame")


class QosPipelineTest(unittest.TestCase):
    OPKSINK_TESTS = {
        "test_adaptive_defaults_and_live_mode_switch",
        "test_sink_qos_is_enabled_by_default",
        "test_fixed_cadence_and_fps_feedback",
        "test_enabling_opksink_uses_only_drain_native_qos",
        "test_opksink_feedback_reaches_opkinfer",
        "test_sink_publishes_completed_input_windows",
        "test_sink_feedback_reaches_inference_during_stall",
    }

    @classmethod
    def setUpClass(cls) -> None:
        cls.Gst = load_gstreamer_plugins(GST_PLUGIN_PATHS)
        from gi.repository import GObject

        cls.GObject = GObject

    def setUp(self) -> None:
        self.uses_opksink = self._testMethodName in self.OPKSINK_TESTS
        self.delay_op = DelayOpController(DELAY_OP_PATH)
        self.addCleanup(self.delay_op.close)
        self.upstream_delay = DelayOpController(DELAY_OP_PATH)
        self.addCleanup(self.upstream_delay.close)
        self.directory = tempfile.TemporaryDirectory(prefix="opk-qos-")
        self.addCleanup(self.directory.cleanup)

        descriptors = {
            control_id: write_test_opchain(
                self.directory.name,
                control_id,
                {"control-handle": controller.handle},
            )
            for control_id, controller in (("inactive", self.upstream_delay), ("infer", self.delay_op))
        }

        output = (
            "opksink name=output"
            if self.uses_opksink
            else "fakesink name=output async=false sync=false qos=false"
        )
        self.pipeline = self.Gst.parse_launch(
            # The inactive instance verifies that QoS reaches the next active
            # inference element instead of being consumed unconditionally.
            "appsrc name=source is-live=true format=time "
            "caps=video/x-raw,format=BGRA,width=16,height=16 ! "
            f'opkinfer name=inactive opchain-path="{descriptors["inactive"]}" '
            "active=false ! "
            f'opkinfer name=infer opchain-path="{descriptors["infer"]}" '
            "active=true ! "
            "opktracker name=tracker max-missed-frames=15 qos=false ! "
            "opkperformance name=performance enabled=false qos=false ! "
            "opkosd name=osd enabled=false qos=false ! "
            f"{output}"
        )
        self.addCleanup(self.stop_pipeline)

        element_names = (
            "source",
            "inactive",
            "infer",
            "tracker",
            "performance",
            "osd",
            "output",
        )
        self.elements = {
            name: self.pipeline.get_by_name(name) for name in element_names
        }
        self.assertIsNotNone(self.elements["source"])
        if self.uses_opksink:
            sink = self.elements["output"]
            with ExitStack() as reservations:
                ports, _ = reserve_ports(reservations, len(PORT_PROPERTIES))
                for name, port in zip(PORT_PROPERTIES, ports):
                    sink.set_property(name, port)
            self.elements["drain_fakesink"] = sink.get_by_name("drain_fakesink")
            self.elements["vconv"] = sink.get_by_name("vconv")
            self.assertIsNotNone(self.elements["drain_fakesink"])
        self.flow_monitor = EventFlowMonitor(
            self.elements["source"], self.elements["infer"], self.Gst, self.GObject
        )
        self.qos_accepted = threading.Event()
        self.elements["infer"].connect(
            "notify::qos-accepted-events-debug", self._on_qos_accepted
        )
        self.frame_duration = self.Gst.SECOND // 30

    def _on_qos_accepted(self, _element: Any, _property: Any) -> None:
        self.qos_accepted.set()

    def stop_pipeline(self) -> None:
        if self.pipeline is None:
            return
        release_pipeline(self.pipeline, self.Gst)
        if hasattr(self, "flow_monitor"):
            self.flow_monitor.close()
            self.flow_monitor = None
        self.elements.clear()
        self.pipeline = None
        # Pad probes and PyGObject wrappers can form cycles. Collect them before the
        # next test creates another pipeline.
        gc.collect()

    def start_pipeline(self, delay_milliseconds: int = 0) -> None:
        self.assertNotEqual(
            self.pipeline.set_state(self.Gst.State.PLAYING),
            self.Gst.StateChangeReturn.FAILURE,
        )
        # get_state() waits for an asynchronous state transition; it does not change
        # the requested state itself.
        state_change, current_state, pending_state = self.pipeline.get_state(
            self.Gst.SECOND
        )
        self.assertIn(
            state_change,
            (
                self.Gst.StateChangeReturn.SUCCESS,
                self.Gst.StateChangeReturn.NO_PREROLL,
            ),
        )
        self.assertEqual(current_state, self.Gst.State.PLAYING)
        self.assertEqual(pending_state, self.Gst.State.VOID_PENDING)
        self.delay_op.set_delay(delay_milliseconds)

    def enable_inference_qos(self) -> None:
        self.elements["infer"].set_property("qos-enabled", True)

    def enable_controlled_inference_qos(self) -> None:
        self.enable_inference_qos()
        if self.uses_opksink:
            # These tests inject exact events. Native converter feedback would add
            # unrelated QoS messages to the same pipeline bus.
            self.elements["vconv"].set_property("qos", False)

    def establish_segment(self) -> None:
        # appsrc sends its initial SEGMENT with the first buffer, and opkinfer
        # correctly clears QoS state on that event. Prime it before exact events,
        # then reset counters so each test still begins from zero.
        self.delay_op.set_delay(0)
        self.flow_monitor.push_buffer(0)
        self.elements["infer"].set_property("qos-enabled", False)
        self.elements["infer"].set_property("qos-enabled", True)

    def push_gap(self, pts: int) -> None:
        source_pad = self.elements["source"].get_static_pad("src")
        self.assertTrue(source_pad.push_event(self.Gst.Event.new_gap(pts, self.frame_duration)))

    def push_qos_event(
        self, lateness: int, timestamp: int, proportion: float = 0.75
    ) -> None:
        infer_src_pad = self.elements["infer"].get_static_pad("src")
        self.assertTrue(
            infer_src_pad.send_event(
                self.Gst.Event.new_qos(
                    self.Gst.QOSType.UNDERFLOW,
                    proportion,
                    lateness,
                    timestamp,
                )
            ),
            "the controlled QoS event was not accepted",
        )

    def pop_qos_message(self, failure_message: str) -> Any:
        deadline = time.monotonic_ns() + self.Gst.SECOND
        while (remaining := deadline - time.monotonic_ns()) > 0:
            message = self.pipeline.get_bus().timed_pop_filtered(
                remaining,
                self.Gst.MessageType.QOS | self.Gst.MessageType.ERROR,
            )
            if message is None:
                break
            if message.type == self.Gst.MessageType.ERROR:
                error, debug = message.parse_error()
                self.fail(f"pipeline error: {error.message}: {debug}")
            if message.src.get_name() == "infer":
                return message
        self.fail(failure_message)

    def assert_no_qos_message(self, failure_message: str) -> None:
        self.assertIsNone(
            self.pipeline.get_bus().timed_pop_filtered(
                100 * self.Gst.MSECOND,
                self.Gst.MessageType.QOS | self.Gst.MessageType.ERROR,
            ),
            failure_message,
        )

    def test_sink_qos_is_enabled_by_default(self) -> None:
        self.assertFalse(self.elements["infer"].get_property("qos-enabled"))
        self.assertTrue(self.elements["output"].get_property("qos-enabled"))
        self.assertTrue(self.elements["drain_fakesink"].get_property("sync"))
        self.assertTrue(self.elements["drain_fakesink"].get_property("qos"))
        self.elements["output"].set_property("qos-enabled", False)
        self.assertFalse(self.elements["output"].get_property("qos-enabled"))
        self.assertFalse(self.elements["drain_fakesink"].get_property("sync"))
        self.assertFalse(self.elements["drain_fakesink"].get_property("qos"))
        self.assertTrue(self.elements["vconv"].get_property("qos"))

    def observe_inference_stride(self) -> queue.Queue[int]:
        changes: queue.Queue[int] = queue.Queue()
        self.elements["infer"].connect(
            "notify::current-inference-n",
            lambda element, _property: changes.put(element.get_property("current-inference-n")),
        )
        return changes

    def test_adaptive_defaults_and_live_mode_switch(self) -> None:
        infer = self.elements["infer"]
        self.assertFalse(infer.get_property("adaptive-enabled"))
        self.assertEqual(infer.get_property("target-fps"), 24.0)
        self.assertEqual(infer.get_property("max-inference-n"), 8)
        self.assertEqual(infer.get_property("manual-inference-n"), 0)
        self.assertEqual(infer.get_property("current-inference-n"), 1)
        infer.set_property("target-fps", 0.0)
        self.assertEqual(infer.get_property("target-fps"), 24.0)

        self.enable_controlled_inference_qos()
        self.start_pipeline()
        received: queue.Queue[tuple[int, bool]] = queue.Queue()

        def observe_sink_buffer(_pad: Any, info: Any) -> Any:
            buffer = info.get_buffer()
            api = self.GObject.type_from_name("com_arm_opk_meta_FrameResultsAPI_v2")
            received.put((buffer.pts, buffer.get_meta(api) is not None))
            return self.Gst.PadProbeReturn.OK

        sink_pad = self.elements["output"].get_static_pad("sink")
        probe = sink_pad.add_probe(self.Gst.PadProbeType.BUFFER, observe_sink_buffer)
        self.addCleanup(sink_pad.remove_probe, probe)

        def push_buffer(pts: int) -> None:
            self.flow_monitor.push_buffer(pts)
            self.assertEqual(received.get(timeout=1), (pts, True))

        self.establish_segment()
        self.assertEqual(received.get(timeout=1), (0, True))
        stride_changes = self.observe_inference_stride()
        infer.set_property("adaptive-enabled", True)
        self.assertTrue(infer.get_property("adaptive-enabled"))
        self.delay_op.set_delay(50)  # Exceeds the negotiated 30 FPS frame budget.
        pts = self.Gst.SECOND
        self.push_qos_event(self.Gst.SECOND, pts)
        before = self.delay_op.completed_executions()
        for count in (1, 2, 3):
            push_buffer(pts)
            self.assertEqual(self.delay_op.completed_executions() - before, count)
            pts += self.frame_duration
        self.assert_no_qos_message("adaptive mode applied short-term QoS skipping")

        infer.set_property("manual-inference-n", 3)
        self.assertEqual(infer.get_property("current-inference-n"), 3)
        infer.set_property("manual-inference-n", 3)
        before = self.delay_op.completed_executions()
        for count in (1, 1, 1, 2, 2, 2, 3):
            push_buffer(pts)
            self.assertEqual(self.delay_op.completed_executions() - before, count)
            pts += self.frame_duration

        infer.set_property("manual-inference-n", 0)
        self.assertEqual(infer.get_property("current-inference-n"), 1)
        before = self.delay_op.completed_executions()
        push_buffer(pts)
        self.assertEqual(self.delay_op.completed_executions() - before, 1)
        pts += self.frame_duration

        infer.set_property("manual-inference-n", 3)
        infer.set_property("adaptive-enabled", False)
        self.assertEqual(infer.get_property("current-inference-n"), 3)
        infer.set_property("manual-inference-n", 0)
        self.assertEqual(infer.get_property("current-inference-n"), 1)
        for stride in (3, 1, 3, 1):
            self.assertEqual(stride_changes.get_nowait(), stride)
        self.assertTrue(stride_changes.empty())
        self.delay_op.set_delay(0)
        self.push_qos_event(self.frame_duration, pts)
        push_buffer(pts)
        self.pop_qos_message("disabling adaptive mode did not restore short-term QoS")
        self.assertEqual(self.delay_op.completed_executions() - before, 1)
        for offset in (2, 3):
            push_buffer(pts + offset * self.frame_duration)
        self.assertEqual(self.delay_op.completed_executions() - before, 3)

    def test_gap_preserves_manual_inference_cadence(self) -> None:
        self.start_pipeline()
        self.establish_segment()
        infer = self.elements["infer"]
        infer.set_property("adaptive-enabled", True)
        infer.set_property("manual-inference-n", 3)
        before = self.delay_op.completed_executions()

        for frame_index, count in ((1, 1), (2, 1), (4, 1), (5, 2)):
            if frame_index == 4:
                self.push_gap(3 * self.frame_duration)
            self.flow_monitor.push_buffer(frame_index * self.frame_duration)
            self.assertEqual(self.delay_op.completed_executions() - before, count)

    def test_rejected_seek_preserves_manual_inference_cadence(self) -> None:
        self.start_pipeline()
        self.establish_segment()
        infer = self.elements["infer"]
        infer.set_property("adaptive-enabled", True)
        infer.set_property("manual-inference-n", 3)
        before = self.delay_op.completed_executions()

        for frame_index, count in ((1, 1), (2, 1), (3, 1), (4, 2)):
            if frame_index == 3:
                self.assertFalse(
                    self.pipeline.seek_simple(
                        self.Gst.Format.TIME, self.Gst.SeekFlags.FLUSH, self.Gst.SECOND
                    )
                )
            self.flow_monitor.push_buffer(frame_index * self.frame_duration)
            self.assertEqual(self.delay_op.completed_executions() - before, count)

    def test_fixed_cadence_and_fps_feedback(self) -> None:
        upstream = self.elements["inactive"]
        downstream = self.elements["infer"]
        sink = self.elements["output"]
        sink.set_property("qos-enabled", False)
        self.start_pipeline()
        self.flow_monitor.push_buffer(0)
        upstream.set_property("active", True)
        upstream.set_property("manual-inference-n", 2)
        downstream.set_property("manual-inference-n", 3)
        for element in (upstream, downstream):
            self.assertFalse(element.get_property("adaptive-enabled"))
            self.assertFalse(element.get_property("qos-enabled"))
        self.assertFalse(sink.get_property("qos-enabled"))
        self.assertEqual(upstream.get_property("current-inference-n"), 2)
        self.assertEqual(downstream.get_property("current-inference-n"), 3)
        before = self.delay_op.completed_executions()
        for frame in range(7):
            self.flow_monitor.push_buffer((frame + 1) * self.frame_duration)
            self.assertEqual(self.upstream_delay.completed_executions(), 1 + frame // 2)
            self.assertEqual(self.delay_op.completed_executions() - before, 1 + frame // 3)

        upstream.set_property("active", False)
        self.assertEqual(upstream.get_property("current-inference-n"), 1)
        upstream.set_property("active", True)
        self.flow_monitor.push_buffer(8 * self.frame_duration)
        self.assertEqual(self.upstream_delay.completed_executions(), 5)

        # A fixed downstream stage forwards samples even with its adaptive switch on.
        downstream.set_property("adaptive-enabled", True)
        upstream.set_property("adaptive-enabled", True)
        upstream.set_property("manual-inference-n", 0)
        observed = []

        def observe_sample(pad: Any, info: Any) -> Any:
            if info.get_event().has_name("opk-video-input-fps"):
                observed.append(pad.get_parent_element().name)
            return self.Gst.PadProbeReturn.OK

        for element in (self.elements["source"], upstream):
            pad = element.get_static_pad("src")
            probe = pad.add_probe(self.Gst.PadProbeType.EVENT_UPSTREAM, observe_sample)
            self.addCleanup(pad.remove_probe, probe)
        sample = self.Gst.Structure.new_empty("opk-video-input-fps")
        end = self.Gst.util_get_timestamp()
        for name, value in (("buffer-count", 30), ("window-start", end - self.Gst.SECOND),
                            ("window-end", end)):
            sample.set_value(name, self.GObject.Value(self.GObject.TYPE_UINT64, value))
        event = self.Gst.Event.new_custom(self.Gst.EventType.CUSTOM_UPSTREAM, sample)
        self.assertTrue(downstream.get_static_pad("src").send_event(event))
        self.assertEqual(observed, ["inactive"])
        self.assertEqual(downstream.get_property("current-inference-n"), 3)

    def observe_sink_windows(self) -> queue.Queue[tuple[int, int, int]]:
        samples: queue.Queue[tuple[int, int, int]] = queue.Queue()

        def observe(_pad: Any, info: Any) -> Any:
            event = info.get_event()
            if event is not None and event.has_name("opk-video-input-fps"):
                sample = event.get_structure()
                samples.put(
                    (
                        sample.get_value("buffer-count"),
                        sample.get_value("window-start"),
                        sample.get_value("window-end"),
                    )
                )
            return self.Gst.PadProbeReturn.OK

        pad = self.elements["infer"].get_static_pad("src")
        probe = pad.add_probe(self.Gst.PadProbeType.EVENT_UPSTREAM, observe)
        self.addCleanup(pad.remove_probe, probe)
        return samples

    def observe_sink_buffers(self) -> queue.Queue[int]:
        buffers: queue.Queue[int] = queue.Queue()

        def observe(_pad: Any, info: Any) -> Any:
            buffers.put(info.get_buffer().pts)
            return self.Gst.PadProbeReturn.OK

        pad = self.elements["output"].get_static_pad("sink")
        probe = pad.add_probe(self.Gst.PadProbeType.BUFFER, observe)
        self.addCleanup(pad.remove_probe, probe)
        return buffers

    def expect_sink_window(
        self, samples: queue.Queue[tuple[int, int, int]], expected_count: int
    ) -> tuple[int, int]:
        count, start, end = samples.get(timeout=1.8)
        self.assertEqual(count, expected_count)
        self.assertEqual(end - start, self.Gst.SECOND)
        self.assertLessEqual(end, self.Gst.util_get_timestamp())
        return start, end

    def test_sink_publishes_completed_input_windows(self) -> None:
        output = self.elements["output"]
        output.set_property("qos-enabled", True)
        self.elements["vconv"].set_property("qos", False)
        samples = self.observe_sink_windows()
        buffers = self.observe_sink_buffers()
        self.start_pipeline()

        self.expect_sink_window(samples, 0)
        for pts in (0, self.frame_duration):
            self.flow_monitor.push_buffer(pts)
            self.assertEqual(buffers.get(timeout=1), pts)
        _, positive_end = self.expect_sink_window(samples, 2)
        zero_start, _ = self.expect_sink_window(samples, 0)
        self.assertEqual(zero_start, positive_end)

        self.assertNotEqual(
            self.pipeline.set_state(self.Gst.State.PAUSED),
            self.Gst.StateChangeReturn.FAILURE,
        )
        self.assertEqual(self.pipeline.get_state(self.Gst.SECOND)[1], self.Gst.State.PAUSED)
        with self.assertRaises(queue.Empty):
            samples.get(timeout=1.15)
        resumed_at = self.Gst.util_get_timestamp()
        self.start_pipeline()
        resumed_start, _ = self.expect_sink_window(samples, 0)
        self.assertGreaterEqual(resumed_start, resumed_at)

        source_pad = self.elements["source"].get_static_pad("src")
        self.assertTrue(source_pad.push_event(self.Gst.Event.new_flush_start()))
        with self.assertRaises(queue.Empty):
            samples.get(timeout=1.15)
        flush_stopped_at = self.Gst.util_get_timestamp()
        self.assertTrue(source_pad.push_event(self.Gst.Event.new_flush_stop(False)))
        flush_restart, _ = self.expect_sink_window(samples, 0)
        self.assertGreaterEqual(flush_restart, flush_stopped_at)

        output.set_property("qos-enabled", False)
        with self.assertRaises(queue.Empty):
            samples.get(timeout=1.15)
        enabled_at = self.Gst.util_get_timestamp()
        output.set_property("qos-enabled", True)
        qos_restart, _ = self.expect_sink_window(samples, 0)
        self.assertGreaterEqual(qos_restart, enabled_at)

        self.assertTrue(source_pad.push_event(self.Gst.Event.new_eos()))
        with self.assertRaises(queue.Empty):
            samples.get(timeout=2.15)
        self.assertEqual(self.pipeline.get_state(0)[1], self.Gst.State.PLAYING)

        self.assertTrue(source_pad.push_event(self.Gst.Event.new_flush_start()))
        replay_started_at = self.Gst.util_get_timestamp()
        self.assertTrue(source_pad.push_event(self.Gst.Event.new_flush_stop(False)))
        segment = self.Gst.Segment()
        segment.init(self.Gst.Format.TIME)
        self.assertTrue(source_pad.push_event(self.Gst.Event.new_segment(segment)))
        self.flow_monitor.push_buffer(0)
        self.assertEqual(buffers.get(timeout=1), 0)
        replay_start, _ = self.expect_sink_window(samples, 1)
        self.assertGreaterEqual(replay_start, replay_started_at)

    def test_sink_feedback_reaches_inference_during_stall(self) -> None:
        infer = self.elements["infer"]
        infer.set_property("adaptive-enabled", True)
        infer.set_property("max-inference-n", 4)
        self.elements["output"].set_property("qos-enabled", True)
        self.elements["vconv"].set_property("qos", False)
        samples = self.observe_sink_windows()
        buffers = self.observe_sink_buffers()
        stride_changes = self.observe_inference_stride()
        self.start_pipeline()

        previous_end = None
        for _ in range(3):
            start, end = self.expect_sink_window(samples, 0)
            if previous_end is not None:
                self.assertEqual(start, previous_end)
            self.assertEqual(infer.get_property("current-inference-n"), 1)
            previous_end = end

        self.flow_monitor.push_buffer(0)
        self.assertEqual(buffers.get(timeout=1), 0)
        _, boundary = self.expect_sink_window(samples, 1)
        completed = self.delay_op.completed_executions()
        self.delay_op.set_delay(8500)
        self.delay_op.block_next_process()
        self.flow_monitor.enqueue_buffer(self.frame_duration)
        try:
            self.assertTrue(self.delay_op.wait_until_blocked())
        finally:
            self.delay_op.release_process()

        start, _ = self.expect_sink_window(samples, 0)
        self.assertEqual(start, boundary)
        self.assertEqual(self.delay_op.completed_executions(), completed)
        self.assertTrue(buffers.empty(), "A buffer reached opksink before the stall sample")

        self.flow_monitor.enqueue_buffer(2 * self.frame_duration)
        self.flow_monitor.enqueue_buffer(3 * self.frame_duration)
        self.assertEqual(stride_changes.get(timeout=4), 2)
        self.assertEqual(stride_changes.get(timeout=4), 3)
        self.assertEqual(self.delay_op.completed_executions(), completed)
        self.assertTrue(buffers.empty(), "A buffer reached opksink during the stall")

        self.delay_op.set_delay(0)
        for frame_index in (1, 2, 3):
            self.assertEqual(buffers.get(timeout=5), frame_index * self.frame_duration)

        learned_stride = infer.get_property("current-inference-n")
        self.assertGreaterEqual(learned_stride, 3)
        for stride in range(4, learned_stride + 1):
            self.assertEqual(stride_changes.get(timeout=1), stride)
        self.push_gap(4 * self.frame_duration)
        self.assertEqual(infer.get_property("current-inference-n"), learned_stride)
        self.assertTrue(stride_changes.empty())

        self.assertNotEqual(
            self.pipeline.set_state(self.Gst.State.PAUSED),
            self.Gst.StateChangeReturn.FAILURE,
        )
        self.assertEqual(stride_changes.get(timeout=1), 1)
        self.assertTrue(stride_changes.empty())

    def test_enabling_opksink_uses_only_drain_native_qos(self) -> None:
        self.elements["output"].set_property("qos-enabled", True)

        self.assertTrue(self.elements["drain_fakesink"].get_property("sync"))
        self.assertTrue(self.elements["drain_fakesink"].get_property("qos"))
        self.assertTrue(
            self.elements["vconv"].get_property("qos"),
            "opksink must preserve the converter's default QoS behavior",
        )
        for element_name in ("inactive", "infer", "tracker", "performance", "osd"):
            self.assertFalse(
                self.elements[element_name].get_property("qos"),
                f"{element_name} must not drop the main video buffer",
            )
        self.assertEqual(
            self.elements["tracker"].get_property("max-missed-frames"), 15
        )

    def test_opkperformance_generates_overlay_when_enabled(self) -> None:
        output_received = threading.Event()
        self.elements["output"].set_property("signal-handoffs", True)
        self.elements["output"].connect(
            "handoff", lambda *_arguments: output_received.set()
        )
        self.elements["performance"].set_property("update-interval", 1)
        self.elements["performance"].set_property("enabled", True)
        self.assertEqual(
            self.elements["performance"].get_property("update-interval"), 1
        )
        self.assertTrue(self.elements["performance"].get_property("enabled"))
        self.start_pipeline()

        for frame_index in range(3):
            output_received.clear()
            self.flow_monitor.push_buffer(frame_index * self.frame_duration)
            self.assertTrue(output_received.wait(1))

        self.elements["performance"].set_property("show-all-metrics", True)
        self.assertTrue(
            self.elements["performance"].get_property("show-all-metrics")
        )
        output_received.clear()
        self.flow_monitor.push_buffer(3 * self.frame_duration)
        self.assertTrue(output_received.wait(1))

    def test_opksink_feedback_reaches_opkinfer(self) -> None:
        self.enable_inference_qos()
        self.elements["output"].set_property("qos-enabled", True)
        self.start_pipeline()

        # Force the drain to treat buffers as late without a wall-clock sleep. The
        # first buffer establishes GstBaseSink's timing history; the second produces
        # native QoS feedback.
        self.elements["drain_fakesink"].set_property(
            "ts-offset", -self.Gst.SECOND
        )
        self.elements["drain_fakesink"].set_property("max-lateness", 0)
        feedback_start = 100 * self.Gst.MSECOND
        accepted_events = self.elements["infer"].get_property(
            "qos-accepted-events-debug"
        )
        self.qos_accepted.clear()
        self.flow_monitor.push_buffer(feedback_start)
        self.flow_monitor.push_buffer(feedback_start + self.frame_duration)
        self.assertTrue(
            self.flow_monitor.wait_for_qos_event(),
            "the enabled opksink drain did not generate upstream QoS",
        )
        self.assertGreaterEqual(self.flow_monitor.received_qos_events, 1)
        self.assertEqual(self.flow_monitor.forwarded_qos_events, 0)
        self.assertTrue(
            self.qos_accepted.wait(1),
            "opkinfer did not commit the native QoS event",
        )
        self.assertGreater(
            self.elements["infer"].get_property("qos-accepted-events-debug"),
            accepted_events,
        )

        self.flow_monitor.push_buffer(feedback_start + 2 * self.frame_duration)
        message = self.pop_qos_message(
            "real opksink feedback did not produce a opkinfer QoS message"
        )
        self.assertEqual(message.src.get_name(), "infer")

    def test_inactive_opkinfer_forwards_qos(self) -> None:
        self.enable_controlled_inference_qos()
        self.start_pipeline()

        infer_sink_pad = self.elements["infer"].get_static_pad("sink")
        self.assertEqual(self.flow_monitor.forwarded_qos_events, 0)
        self.assertTrue(
            infer_sink_pad.push_event(
                self.Gst.Event.new_qos(
                    self.Gst.QOSType.UNDERFLOW, 0.75, 1, 0
                )
            )
        )
        self.assertEqual(
            self.flow_monitor.forwarded_qos_events,
            1,
            "inactive opkinfer did not forward QoS",
        )

    def test_processing_latency_skips_only_the_next_stale_frame(self) -> None:
        self.enable_controlled_inference_qos()
        self.start_pipeline()
        self.establish_segment()
        self.delay_op.set_delay(50)
        proactive_start = 2 * self.Gst.SECOND
        self.push_qos_event(5 * self.Gst.MSECOND, proactive_start)
        self.assertEqual(
            self.flow_monitor.forwarded_qos_events,
            0,
            "active opkinfer forwarded QoS to an upstream video element",
        )

        # The 5 ms lateness has recovered by the next 30 FPS frame, so the 50 ms
        # Delay Op executes and makes only the immediately following frame stale.
        self.flow_monitor.push_buffer(proactive_start + self.frame_duration)
        self.assert_no_qos_message(
            "a recoverable timing spike incorrectly skipped inference"
        )
        self.flow_monitor.push_buffer(proactive_start + self.frame_duration + 1)
        message = self.pop_qos_message(
            "opkinfer did not proactively skip within its measured latency"
        )
        self.assertEqual(message.src.get_name(), "infer")
        values = message.parse_qos_values()
        self.assertEqual(values.jitter, 0)
        self.assertEqual(values.proportion, 1.0)

        self.flow_monitor.push_buffer(proactive_start + self.frame_duration + 2)
        self.assert_no_qos_message("proactive QoS skipped one frame too many")

    def test_restricted_write_does_not_wait_for_stopping_inference(self) -> None:
        self.start_pipeline()
        self.delay_op.block_next_process()
        infer = self.elements["infer"]
        original = infer.get_property("copy-input")
        frame_width = frame_height = 16
        bgra_bytes_per_pixel = 4
        buffer = self.Gst.Buffer.new_allocate(
            None, frame_width * frame_height * bgra_bytes_per_pixel, None
        )
        buffer.pts = self.Gst.SECOND
        buffer.duration = self.frame_duration
        self.elements["source"].emit("push-buffer", buffer)
        stop_thread = threading.Thread(
            target=self.pipeline.set_state, args=(self.Gst.State.READY,), daemon=True
        )
        setter_thread = threading.Thread(
            target=infer.set_property, args=("copy-input", not original), daemon=True
        )
        transition_timeout_seconds = 5
        poll_interval_seconds = 0.01
        try:
            self.assertTrue(self.delay_op.wait_until_blocked())
            stop_thread.start()
            deadline = time.monotonic() + transition_timeout_seconds
            while (infer.get_state(0)[2] != self.Gst.State.READY
                   and time.monotonic() < deadline):
                time.sleep(poll_interval_seconds)
            self.assertEqual(infer.get_state(0)[2], self.Gst.State.READY)
            setter_thread.start()
            setter_thread.join(transition_timeout_seconds)
            self.assertFalse(setter_thread.is_alive(), "setter blocked behind streaming teardown")
            self.assertEqual(infer.get_property("copy-input"), original)
            warning = self.pipeline.get_bus().timed_pop_filtered(
                self.Gst.SECOND, self.Gst.MessageType.WARNING
            )
            self.assertIsNotNone(warning)
            self.assertIn("copy-input", warning.parse_warning()[0].message)
        finally:
            self.delay_op.release_process()
            if stop_thread.ident is not None:
                stop_thread.join(transition_timeout_seconds)
            if setter_thread.ident is not None:
                setter_thread.join(transition_timeout_seconds)
        self.assertFalse(stop_thread.is_alive())
        infer.set_property("copy-input", not original)
        self.assertEqual(infer.get_property("copy-input"), not original)

    def test_lifecycle_reset_discards_in_flight_latency(self) -> None:
        self.enable_controlled_inference_qos()
        self.start_pipeline(delay_milliseconds=50)
        self.delay_op.block_next_process()
        push_errors = []

        def push_blocked_buffer() -> None:
            try:
                self.flow_monitor.push_buffer(3 * self.Gst.SECOND)
            except BaseException as error:  # Propagate worker assertions below.
                push_errors.append(error)

        push_thread = threading.Thread(target=push_blocked_buffer)
        push_thread.start()
        try:
            self.assertTrue(
                self.delay_op.wait_until_blocked(),
                "Delay Op did not enter its deterministic test gate",
            )
            self.elements["infer"].set_property("active", False)
            self.elements["infer"].set_property("active", True)
        finally:
            self.delay_op.release_process()
        push_thread.join(1)
        self.assertFalse(push_thread.is_alive(), "blocked frame did not finish")
        if push_errors:
            raise push_errors[0]

        self.delay_op.set_delay(0)
        self.flow_monitor.push_buffer(3 * self.Gst.SECOND + self.frame_duration)
        self.assert_no_qos_message(
            "in-flight inference restored QoS state after a lifecycle reset"
        )

    def test_event_skip_reports_standard_qos_fields_and_recovers(self) -> None:
        self.enable_controlled_inference_qos()
        self.start_pipeline()
        self.establish_segment()
        event_timestamp = 4 * self.Gst.SECOND
        self.push_qos_event(40 * self.Gst.MSECOND, event_timestamp)

        skipped_frame_pts = event_timestamp + self.frame_duration
        self.flow_monitor.push_buffer(skipped_frame_pts)
        self.assertTrue(
            self.flow_monitor.infer_has_frame_results_meta,
            "a QoS-skipped frame did not carry FrameResultsMeta",
        )
        message = self.pop_qos_message("opkinfer did not post a QoS message")
        self.assertEqual(message.src.get_name(), "infer")
        values = message.parse_qos_values()
        timing = message.parse_qos()
        stats = message.parse_qos_stats()
        self.assertAlmostEqual(values.proportion, 0.75)
        self.assertEqual(
            values.jitter,
            event_timestamp + 40 * self.Gst.MSECOND - skipped_frame_pts,
        )
        self.assertEqual(values.quality, self.Gst.FORMAT_PERCENT_MAX)
        self.assertEqual(timing.timestamp, skipped_frame_pts)
        self.assertEqual(stats.format, self.Gst.Format.BUFFERS)
        self.assertEqual(stats.processed, 0)
        self.assertEqual(stats.dropped, 1)

        self.flow_monitor.push_buffer(event_timestamp + 2 * self.frame_duration)
        self.assert_no_qos_message("inference did not resume after timestamps caught up")

    def test_recovery_boundary_is_inclusive(self) -> None:
        self.enable_controlled_inference_qos()
        self.start_pipeline()
        self.establish_segment()
        boundary_timestamp = 5 * self.Gst.SECOND
        self.push_qos_event(
            self.frame_duration, boundary_timestamp, proportion=1.0
        )

        self.flow_monitor.push_buffer(boundary_timestamp + self.frame_duration)
        message = self.pop_qos_message(
            "opkinfer processed a frame at the inclusive recovery boundary"
        )
        self.assertEqual(message.src.get_name(), "infer")

    def test_gap_clears_pending_legacy_lateness_skip(self) -> None:
        self.enable_controlled_inference_qos()
        self.start_pipeline()
        self.establish_segment()
        event_timestamp = self.Gst.SECOND
        self.push_qos_event(3 * self.frame_duration, event_timestamp)
        before = self.delay_op.completed_executions()

        self.push_gap(event_timestamp + self.frame_duration)
        self.flow_monitor.push_buffer(event_timestamp + 2 * self.frame_duration)
        self.assertEqual(self.delay_op.completed_executions() - before, 1)
        self.assert_no_qos_message("Legacy lateness survived the GAP")

    def test_disabling_qos_clears_pending_state(self) -> None:
        self.enable_controlled_inference_qos()
        self.start_pipeline()
        self.establish_segment()
        self.push_qos_event(self.Gst.SECOND, 6 * self.Gst.SECOND)

        self.elements["infer"].set_property("qos-enabled", False)
        self.elements["infer"].set_property("qos-enabled", True)
        self.flow_monitor.push_buffer(6 * self.Gst.SECOND + self.frame_duration)
        self.assert_no_qos_message("QoS state survived disable and re-enable")

    def test_disabling_inference_clears_pending_qos_event(self) -> None:
        self.enable_controlled_inference_qos()
        self.start_pipeline()
        self.establish_segment()
        self.push_qos_event(self.Gst.SECOND, 7 * self.Gst.SECOND)

        self.elements["infer"].set_property("active", False)
        self.elements["infer"].set_property("active", True)
        self.flow_monitor.push_buffer(7 * self.Gst.SECOND + self.frame_duration)
        self.assert_no_qos_message("QoS event survived inference disable and re-enable")


def push_comparison_frames(gst: Any, source: Any, stop: threading.Event) -> None:
    frame_duration = gst.SECOND // 30
    pixels = bytes(32 * 32 * 4)
    deadline = time.monotonic_ns()
    while not stop.is_set():
        buffer = gst.Buffer.new_wrapped(pixels)
        buffer.duration = frame_duration
        if source.emit("push-buffer", buffer) != gst.FlowReturn.OK:
            return
        deadline += frame_duration
        now = time.monotonic_ns()
        if deadline <= now:
            deadline += ((now - deadline) // frame_duration + 1) * frame_duration
        stop.wait((deadline - now) / gst.SECOND)


def measure_adaptive_inference(
    gst: Any,
    adaptive: bool,
    phases: tuple[tuple[str, int, int, int], ...],
    *,
    paced_capture: bool = False,
    full_onnx_output: bool = False,
) -> list[tuple[str, float, float, float, int]]:
    with (
        DelayOpController(DELAY_OP_PATH) as delay,
        tempfile.TemporaryDirectory(prefix="opk-adaptive-") as directory,
    ):
        descriptor = write_test_opchain(
            directory, "compare", {"control-handle": delay.handle}
        )
        # Pace capture independently to avoid catch-up bursts after overload.
        source_pipeline = (
            "appsrc name=source is-live=true format=time do-timestamp=true "
            "max-buffers=1 leaky-type=downstream "
            "caps=video/x-raw,format=BGRA,width=32,height=32,framerate=30/1 ! "
            if paced_capture
            else "videotestsrc is-live=true pattern=black ! "
            "video/x-raw,format=BGRA,width=32,height=32,framerate=30/1 ! "
        )
        output_pipeline = "opksink name=sink qos-enabled=true"
        if full_onnx_output:
            # Use the actual preset tail so changing its scaler settings affects the test.
            preset_path = (
                Path(__file__).resolve().parents[2] / "config/pipelines/full-onnx.json"
            )
            commands = json.loads(preset_path.read_text(encoding="utf-8"))["pipeline"]
            rate_index = next(
                index for index, command in enumerate(commands)
                if command.startswith("videorate ")
            )
            output_pipeline = " ".join(commands[rate_index:])

        pipeline = gst.parse_launch(
            f"{source_pipeline}"
            f'opkinfer name=infer opchain-path="{descriptor}" '
            f"adaptive-enabled={str(adaptive).lower()} target-fps=24 max-inference-n=4 ! "
            "identity name=downstream_delay ! "
            f"{output_pipeline}"
        )
        source = pipeline.get_by_name("source")
        infer = pipeline.get_by_name("infer")
        downstream_delay = pipeline.get_by_name("downstream_delay")
        pipeline.get_by_name("sink").get_by_name("vconv").set_property("qos", False)
        pad = infer.get_static_pad("src")
        completion_times: list[int] = []
        pending = []
        boundaries = []

        def observe_buffer(_pad: Any, _info: Any) -> Any:
            if delay.completed_executions() > len(completion_times):
                completion_times.append(gst.util_get_timestamp())
            return gst.PadProbeReturn.OK

        def observe_sample(_pad: Any, info: Any) -> Any:
            event = info.get_event()
            if event is not None and event.has_name("opk-video-input-fps"):
                sample = event.get_structure()
                pending.append(
                    (
                        sample.get_value("window-start"),
                        sample.get_value("window-end"),
                        sample.get_value("buffer-count"),
                        infer.get_property("current-inference-n"),
                    )
                )
            return gst.PadProbeReturn.OK

        probes = [
            (pad, pad.add_probe(gst.PadProbeType.BUFFER, observe_buffer)),
            (pad, pad.add_probe(gst.PadProbeType.EVENT_UPSTREAM, observe_sample)),
        ]
        if full_onnx_output:
            result, scaler = pipeline.iterate_all_by_element_factory_name("videoscale").next()
            if result != gst.IteratorResult.OK:
                raise AssertionError("The full-onnx output is missing videoscale")
            scaler_counts = {"sink": 0, "src": 0}
            scaler_eos = threading.Event()

            def observe_scaler(_pad: Any, info: Any, pad_name: str) -> Any:
                if info.type & gst.PadProbeType.BUFFER:
                    scaler_counts[pad_name] += 1
                elif info.get_event().type == gst.EventType.EOS:
                    scaler_eos.set()
                return gst.PadProbeReturn.OK

            for pad_name in ("sink", "src"):
                scaler_pad = scaler.get_static_pad(pad_name)
                probe_type = gst.PadProbeType.BUFFER
                if pad_name == "src":
                    probe_type |= gst.PadProbeType.EVENT_DOWNSTREAM
                probes.append(
                    (scaler_pad, scaler_pad.add_probe(probe_type, observe_scaler, pad_name))
                )
        stop_source = threading.Event()
        feeder = (
            threading.Thread(
                target=push_comparison_frames,
                args=(gst, source, stop_source),
            )
            if paced_capture
            else None
        )
        try:
            if pipeline.set_state(gst.State.PLAYING) == gst.StateChangeReturn.FAILURE:
                raise AssertionError("Could not start the adaptive comparison pipeline")
            if pipeline.get_state(2 * gst.SECOND)[1] != gst.State.PLAYING:
                raise AssertionError("The adaptive comparison pipeline did not reach PLAYING")
            try:
                for phase, inference_ms, downstream_ms, seconds in phases:
                    delay.set_delay(inference_ms)
                    downstream_delay.set_property("sleep-time", downstream_ms * 1000)
                    begin = gst.util_get_timestamp()
                    if feeder is not None and feeder.ident is None:
                        feeder.start()
                    message = pipeline.get_bus().timed_pop_filtered(
                        seconds * gst.SECOND, gst.MessageType.ERROR
                    )
                    if message is not None:
                        raise AssertionError(f"Comparison pipeline failed: {message.parse_error()}")
                    boundaries.append((phase, begin, gst.util_get_timestamp()))
            finally:
                stop_source.set()
                if feeder is not None and feeder.ident is not None:
                    feeder.join()

            if full_onnx_output:
                if source.emit("end-of-stream") != gst.FlowReturn.OK or not scaler_eos.wait(2):
                    raise AssertionError("EOS did not reach the full-onnx scaler output")
                input_count, output_count = scaler_counts["sink"], scaler_counts["src"]
                print(
                    f"full-onnx scaler buffers: input={input_count} output={output_count}",
                    file=sys.stderr,
                    flush=True,
                )
                if input_count <= 0 or input_count != output_count:
                    raise AssertionError("The full-onnx scaler must forward every input buffer")
        finally:
            release_pipeline(pipeline, gst)
            for probe_pad, probe in probes:
                probe_pad.remove_probe(probe)

    rows = []
    for start, end, buffers, stride in pending:
        elapsed = (end - start) / gst.SECOND
        completed = bisect_left(completion_times, end) - bisect_left(completion_times, start)
        for phase, begin, finish in boundaries:
            if begin <= start and end <= finish:
                rows.append(
                    (
                        phase,
                        round((end - begin) / gst.SECOND, 3),
                        buffers / elapsed,
                        round(completed / elapsed, 2),
                        stride,
                    )
                )
                break
    return rows


def compare_adaptive_inference() -> None:
    gst = load_gstreamer_plugins(GST_PLUGIN_PATHS)
    writer = csv.writer(sys.stdout)
    writer.writerow(
        ("adaptive", "phase", "window_end_s", "sink_input_fps", "inferences_s", "n")
    )
    rows = measure_adaptive_inference(
        gst,
        True,
        (("full-onnx-scaler", 57, 0, 10),),
        paced_capture=True,
        full_onnx_output=True,
    )
    writer.writerows(("on", *row) for row in rows)
    sys.stdout.flush()
    tail = rows[-3:]
    # Allow one count of variation around each one-second boundary.
    if len(tail) != 3 or any(
        stride != 2 or not (23 <= sink_fps <= 25 and 14 <= inference_rate <= 16)
        for _, _, sink_fps, inference_rate, stride in tail
    ):
        raise AssertionError(
            "Expected stride 2, 23–25 sink FPS, and 14–16 completed inferences/s "
            f"in the final three scaler windows: {tail}"
        )

    trial_phases = (
        ("trial-establish", 50, 0, 7),
        ("trial-steady-load", 32, 12, 16),
        ("trial-lower-cost", 25, 12, 12),
    )
    rows = measure_adaptive_inference(gst, True, trial_phases, paced_capture=True)
    writer.writerows(("on", *row) for row in rows)
    sys.stdout.flush()

    established = [row for row in rows if row[0] == "trial-establish"]
    if not established or established[-1][4] != 2 or established[-1][2] < 24:
        raise AssertionError(f"Could not establish stride 2 at target FPS: {established}")

    steady = [row for row in rows if row[0] == "trial-steady-load"]
    strides = [stride for stride, _ in groupby(row[4] for row in steady)]
    if strides != [2, 1, 2]:
        raise AssertionError(f"Expected exactly one failed 2 -> 1 trial: {steady}")
    last_trial = max(index for index, row in enumerate(steady) if row[4] == 1)
    if any(row[4] != 1 or row[2] >= 24 for row in steady[last_trial - 1: last_trial + 1]):
        raise AssertionError(f"Expected rollback after two below-target trial windows: {steady}")
    # The first window reported at stride 2 can overlap the rollback.
    after_rollback = steady[last_trial + 2:]
    if len(after_rollback) < 6 or any(row[2] < 24 for row in after_rollback):
        raise AssertionError(f"Expected six full busy windows at stride 2: {steady}")

    lower_cost = [row for row in rows if row[0] == "trial-lower-cost"]
    strides = [stride for stride, _ in groupby(row[4] for row in lower_cost)]
    tail = lower_cost[-5:]
    if strides != [2, 1] or len(tail) != 5 or any(
        row[2] < 24 or row[4] != 1 for row in tail
    ):
        raise AssertionError(f"Expected a successful retry after inference got cheaper: {lower_cost}")

    phases = (("overload", 50, 0, 7), ("recovery", 0, 0, 9), ("unreachable", 200, 0, 11))
    for adaptive in (False, True):
        rows = measure_adaptive_inference(gst, adaptive, phases)
        writer.writerows(("on" if adaptive else "off", *row) for row in rows)
        sys.stdout.flush()

        expected = {
            "overload": (2, adaptive, 2 if adaptive else 1),
            "recovery": (1, True, 1),
            "unreachable": (2, False, 4 if adaptive else 1),
        }
        for phase, (windows, goal_reached, stride) in expected.items():
            tail = [row for row in rows if row[0] == phase][-windows:]
            if len(tail) != windows or not all(
                (row[2] >= 24) == goal_reached and row[4] == stride for row in tail
            ):
                raise AssertionError(
                    f"Unexpected {phase} result with adaptive={adaptive}: {tail}"
                )
        if not all(1 <= row[4] <= 4 for row in rows):
            raise AssertionError("Adaptive inference cadence exceeded its bounds")


if __name__ == "__main__":
    if COMPARE:
        compare_adaptive_inference()
    else:
        unittest.main(argv=[sys.argv[0]])
