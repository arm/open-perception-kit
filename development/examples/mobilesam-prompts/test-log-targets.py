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


"""Exercise the example with its provisioned MobileSAM model and OPK plugins."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    executable, chain = sys.argv[1:]
    model = Path(chain).with_name("model.json")
    if not model.is_file() or not (model.parent / json.loads(model.read_text())["modelFile"]).is_file():
        print("Provision the MobileSAM graph before running the example integration test")
        return 77

    for targets in (None, "none", "file", "stdout,file"):
        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory) / "opk.log"
            env = dict(os.environ, OPK_LOG_FILE=str(log), OPK_LOG_LEVEL="Info")
            env.pop("OPK_LOG_TARGETS", None)
            if targets:
                env["OPK_LOG_TARGETS"] = targets
            run = subprocess.run(
                [executable, chain, "videotestsrc is-live=true num-buffers=4"],
                env=env, capture_output=True, timeout=45,
            )
            assert run.returncode == 0, (targets, run.stderr)
            records = [json.loads(line) for line in run.stdout.splitlines()]
            assert records and all("frame_results_packet_b64" in row for row in records), targets
            # GStreamer can report independent diagnostics on stderr; match an OPK log message.
            loaded = b"Loading OpChain from file"
            logged_to_file = log.is_file() and loaded in log.read_bytes()
            assert logged_to_file == (targets in ("file", "stdout,file")), targets
            assert (loaded in run.stderr) == (targets in (None, "stdout,file")), targets
    return 0


if __name__ == "__main__":
    sys.exit(main())
