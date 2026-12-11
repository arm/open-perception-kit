<!-- Generated from docs/public/sdk/cpp.md; edit the source and run ./scripts/perception-sdk.sh generate. -->
<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
SPDX-License-Identifier: Apache-2.0

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at https://www.apache.org/licenses/LICENSE-2.0
Unless required by applicable law or agreed to in writing, software distributed
under the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
CONDITIONS OF ANY KIND, either express or implied. See the License for the
specific language governing permissions and limitations under the License.
-->

# C++ SDK

> SDK 1.5.0. The authoritative, version-matched reference and example packet
> are included in `docs/` beside this README.
> Website links below describe the current published documentation and may differ from this package.

The SDK is header-only. Install the C++ toolchain and **exact FlatBuffers header
version** listed in [requirements](https://developer.arm.com/dev-docs/open-perception-kit/sdk/reference#requirements) before configuring;
a different system FlatBuffers package is rejected. Consumers do not need `flatc`
or the OPK runtime libraries to decode packets.

## Build with CMake

Set `SDK` to the [extracted bundle](https://developer.arm.com/dev-docs/open-perception-kit/sdk/). Save this as `CMakeLists.txt` next
to `read_results.cpp` from the next section:

```cmake
cmake_minimum_required(VERSION 3.20)
project(sdk_reader LANGUAGES CXX)
include("${SDK}/cpp/cmake/open_perception_kit.cmake")
open_perception_kit_enable_sdk()
add_executable(read_results read_results.cpp)
target_link_libraries(read_results PRIVATE open_perception_kit::sdk)
```

```bash
cmake -S . -B build -DSDK="$SDK"
cmake --build build
./build/read_results "$SDK/docs/example.packet" detector0
```

For headers outside the default search path, also pass
`-DOPEN_PERCEPTION_KIT_FLATBUFFERS_INCLUDE_DIR=/path/to/flatbuffers/include`.
The example prints `1 detection(s)`.

## Read a packet

```cpp
#include "open_perception_kit.h"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

int main(const int argc, const char *const argv[]) {
    try {
        if (argc != 3) throw std::runtime_error("provide packet path and producer ID");
        std::ifstream input(argv[1], std::ios::binary);
        if (!input) throw std::runtime_error("cannot open packet");
        const std::vector<std::uint8_t> bytes{
            std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        if (input.bad()) throw std::runtime_error("cannot read packet");
        const open_perception_kit::container::envelope env{bytes};
        if (!env.valid()) throw std::runtime_error(env.error());
        using Status = open_perception_kit::container::producer_identity_status;
        if (env.producer_identity() != Status::exact_match &&
            env.producer_identity() != Status::compatible_match)
            throw std::runtime_error("incompatible packet producer");
        bool found = false;
        std::size_t count = 0;
        env.for_each<open_perception_kit::metadata::BoxDetectionsT>([&](const auto &boxes) {
            if (boxes.layer && boxes.layer->producer &&
                boxes.layer->producer->instance_id == argv[2]) {
                found = true;
                count += boxes.detections.size();
            }
        });
        if (!found) throw std::runtime_error("selected producer unavailable or undecodable");
        std::cout << count << " detection(s)\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
```

## Meson and bridge hosts

Vendor the complete `cpp/` tree, then use:

```meson
project('sdk-reader', 'cpp', default_options: ['cpp_std=c++20'])
subdir('vendor/cpp/meson/open_perception_kit')
executable('read_results', 'read_results.cpp', dependencies: open_perception_kit_dep)
```

The optional Python bridge is for trusted in-process scripts, not packet readers.
CMake hosts call `open_perception_kit_enable_python_bridge(host_target)`; Meson
hosts also include `vendor/cpp/meson/open_perception_kit/python_bridge` and use
`open_perception_kit_python_bridge_dep`. These require compatible Python development
headers/libraries. For OPK pipelines, follow [Python script Op](https://developer.arm.com/dev-docs/open-perception-kit/how-to/python-script-op);
the runtime owns bridge registration and interpreter lifetime.

For a custom native host, include `python_bridge/open_perception_kit_python_bridge.h`.
Call `open_perception_kit::python_bridge::append_inittab()` before `Py_Initialize()`.
With Python initialized and the GIL held, create a
`open_perception_kit::python_bridge::scoped_envelope` around the host-owned envelope
and pass its borrowed `py_object()` to the Python callback. Keep the envelope alive
until the scope ends, release Python references while the GIL is held, and destroy
the scope before finalizing Python. Guest proxies expire when that scope ends.
An already-running Python interpreter needs the OPK runtime's attachment path;
do not call `append_inittab()` after initialization.

## Ownership and access

Include `open_perception_kit.h` and use `open_perception_kit::container::envelope`.
`FrameResults` is an OPK runtime alias, not a separate class shipped by this SDK.
Native payload names end in `T`. `count<T>()` counts payloads; `get<T>(index)`
returns an optional reference handle. `for_each<T>()` supplies a const native
payload to the callback. Keep callback references within their callback scope.

Construct results as native objects, then `out.add(std::move(boxes))` and
`out.serialize()` to publish them. The envelope owns its entries; typed access
can lazily unpack them. Unknown or undecodable entries are omitted from typed
iteration. Do not treat outer verification as semantic validation. Apply
[result contracts](https://developer.arm.com/dev-docs/open-perception-kit/sdk/results) and [forwarding rules](https://developer.arm.com/dev-docs/open-perception-kit/sdk/compatibility#forwarding-and-editing).
