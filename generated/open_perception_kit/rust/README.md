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

# Rust SDK

`open_perception_kit` owns decoded FrameResults data and exposes native payload
types under `fb::open_perception_kit::metadata`. The crate pins its FlatBuffers
runtime; consumers do not need a FlatBuffers compiler. See the [reference](https://developer.arm.com/dev-docs/open-perception-kit/sdk/reference)
for this snapshot's package version and Rust edition.

## Install

For a stable release, use `cargo add open_perception_kit`, pin the tested SDK
version in `Cargo.toml`, and commit your application's `Cargo.lock`.
Snapshots are not published as stable crates.io releases.

For a snapshot or offline build, use the [extracted bundle](https://developer.arm.com/dev-docs/open-perception-kit/sdk/):

```toml
[dependencies]
open_perception_kit = { path = "/absolute/path/to/open-perception-kit-1.2.0/rust" }
```

Copy the bundle's `rust/.cargo/config.toml` into the **consumer workspace's**
`.cargo/config.toml`, preserving any existing configuration. Set `directory` to
the absolute extracted `rust/vendor` path. Then run from that workspace:

```bash
cargo generate-lockfile --offline
cargo build --offline --locked
```

Cargo uses the consumer's configuration and lockfile, not those of a path dependency.

## Read a packet

Create a binary project with `cargo new sdk-reader`, add the dependency above,
and replace `src/main.rs` with the program below. With `SDK` pointing to the
bundle, run `cargo run -- "$SDK/docs/example.packet" detector0`.
For an offline workspace, add `--offline --locked` before `--`.
Expected output: `1 detection(s)`.

```rust
use open_perception_kit::fb::open_perception_kit::metadata::BoxDetectionsT;
use open_perception_kit::{payload, Envelope, ProducerIdentityStatus};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 {
        return Err("provide packet path and producer ID".into());
    }
    let env = Envelope::decode(std::fs::read(&args[1])?)?;
    if !matches!(env.producer_identity(),
        ProducerIdentityStatus::ExactMatch | ProducerIdentityStatus::CompatibleMatch)
    {
        return Err("incompatible packet producer".into());
    }
    let matches: Vec<_> = env.for_each(payload::<BoxDetectionsT>())
        .filter(|boxes| boxes.layer.as_ref()
            .and_then(|layer| layer.producer.as_ref())
            .and_then(|producer| producer.instance_id.as_deref()) == Some(args[2].as_str()))
        .collect();
    if matches.is_empty() {
        return Err("selected producer unavailable or undecodable".into());
    }
    let count: usize = matches.iter()
        .map(|boxes| boxes.detections.as_deref().unwrap_or_default().len()).sum();
    println!("{count} detection(s)");
    Ok(())
}
```

## Work with results

Use `payload::<T>()` with `count`, `contains`, `get`, and `for_each`. Counts refer
to payloads, not observations. Handle all selected occurrences; order is not
producer identity. An empty collection is a valid result; no selected typed
payload means unavailable or undecodable.

Generated tables are non-exhaustive: construct them with `Default::default()`
and assign fields. `None` means absent; `Some(0)` is a valid category ID.
To publish, add a native payload with `out.add(boxes)` to an `Envelope::new()`,
then call `out.serialize()`. Use `external_key` and `external_payload` for
application-owned opaque bytes.

`EnvelopeDecodeError` retains invalid input through `bytes()` and `into_bytes()`.
Inspect unknown or malformed entries with `entries()` and `EntryRef`; their
bytes survive serialization. Repacking recognized payloads can lose unknown
fields. For exact forwarding, retain the original bytes. See
[compatibility](https://developer.arm.com/dev-docs/open-perception-kit/sdk/compatibility) and [result contracts](https://developer.arm.com/dev-docs/open-perception-kit/sdk/results).

The [Rust API reference](https://docs.rs/open_perception_kit) describes individual
methods; choose the version matching your installed stable crate. Offline API
documentation can be built with `cargo doc --no-deps --offline` in a configured
vendored workspace.

## Offline reference

Version-matched guides and the example packet are included in `docs/` beside this README.
