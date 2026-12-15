<!-- Generated from docs/public/sdk/rust.md; edit the source and run ./scripts/perception-sdk.sh generate. -->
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

> SDK 1.7.0. The authoritative, version-matched reference and example packet
> are included in `docs/` beside this README.
> Website links below describe the current published documentation and may differ from this package.

`open_perception_kit` owns decoded FrameResults data and exposes native payload
types under `fb::open_perception_kit::metadata`. The crate pins its FlatBuffers
runtime; consumers do not need a FlatBuffers compiler. See the [reference](https://developer.arm.com/dev-docs/open-perception-kit/sdk/reference)
for package requirements. Use the offline copy shipped with your package when
the current website describes a different version.

## Install

For a stable release, use `cargo add open_perception_kit`, pin the tested SDK
version in `Cargo.toml`, and commit your application's `Cargo.lock`.
Snapshots are not published as stable crates.io releases.

For a snapshot or offline build, use the [extracted bundle](https://developer.arm.com/dev-docs/open-perception-kit/sdk/):

```toml
[dependencies]
open_perception_kit = { path = "/absolute/path/to/extracted-sdk/rust" }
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
and replace `src/main.rs` with the program below. Run `cargo run` to create and
decode a synthetic car detection; no bundle or input file is needed.
Expected output: `1 detection(s)`. To read your own data, run
`cargo run -- /path/to/results.packet producer-id`.
For a configured offline workspace, add `--offline --locked` to `cargo run`.

```rust
use open_perception_kit::fb::open_perception_kit::metadata::{
    BoundingBoxT, BoxDetectionT, BoxDetectionsT, ImageSpaceT, LayerInfoT, ProducerInfoT,
};
use open_perception_kit::{payload, Envelope, ProducerIdentityStatus};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().collect();
    let (bytes, producer_id) = match args.len() {
        1 => (example_packet(), "detector0"),
        3 => (std::fs::read(&args[1])?, args[2].as_str()),
        _ => return Err("provide both packet path and producer ID, or neither".into()),
    };
    let env = Envelope::decode(bytes)?;
    if !matches!(env.producer_identity(),
        ProducerIdentityStatus::ExactMatch | ProducerIdentityStatus::CompatibleMatch)
    {
        return Err("incompatible packet producer".into());
    }
    let matches: Vec<_> = env.for_each(payload::<BoxDetectionsT>())
        .filter(|boxes| boxes.layer.as_ref()
            .and_then(|layer| layer.producer.as_ref())
            .and_then(|producer| producer.instance_id.as_deref()) == Some(producer_id))
        .collect();
    if matches.is_empty() {
        return Err("selected producer unavailable or undecodable".into());
    }
    let count: usize = matches.iter()
        .map(|boxes| boxes.detections.as_deref().unwrap_or_default().len()).sum();
    println!("{count} detection(s)");
    Ok(())
}

fn example_packet() -> Vec<u8> {
    let mut space = ImageSpaceT::default();
    space.frame_id = 7;
    space.width = 640;
    space.height = 480;
    space.extent_width = 640.0;
    space.extent_height = 480.0;
    let mut rectangle = BoundingBoxT::default();
    rectangle.x = 10.5;
    rectangle.y = 20.25;
    rectangle.width = 30.75;
    rectangle.height = 40.5;
    rectangle.space = Some(Box::new(space)); // Default units are crop-local pixels.
    let mut detection = BoxDetectionT::default();
    detection.box_ = Some(Box::new(rectangle));
    detection.class_id = Some(3);
    detection.confidence = 0.875;
    detection.text = Some("car".to_owned());
    let mut producer = ProducerInfoT::default();
    producer.instance_id = Some("detector0".to_owned());
    let mut layer = LayerInfoT::default();
    layer.producer = Some(Box::new(producer));
    let mut boxes = BoxDetectionsT::default();
    boxes.layer = Some(Box::new(layer));
    boxes.detections = Some(vec![detection]);
    let mut env = Envelope::new();
    env.add(boxes);
    env.serialize()
}
```

## Work with results

Use `payload::<T>()` with `count`, `contains`, `get`, and `for_each`. Counts refer
to payloads, not observations. Handle all selected occurrences; order is not
producer identity. An empty collection is a valid result; no selected typed
payload means unavailable or undecodable.

Generated tables are non-exhaustive: construct them with `Default::default()`
and assign fields. `None` means absent; `Some(0)` is a valid category ID.
The low-level `*Args` structs are different: exhaustive assessment literals from
1.5 need the field appended in 1.6. See the executable
[assessment construction migration](https://developer.arm.com/dev-docs/open-perception-kit/sdk/compatibility#assessment-construction-apis);
1.7 retains the current `observed_image` fields rather than deleting them.
To publish, add a native payload with `out.add(boxes)` to an `Envelope::new()`,
then call `out.serialize()`. Use `external_key` and `external_payload` for
application-owned opaque bytes.

`EnvelopeDecodeError` retains invalid input through `bytes()` and `into_bytes()`.
Inspect unknown or malformed entries with `entries()` and `EntryRef`; their
bytes survive serialization. Repacking recognized payloads can lose unknown
fields. For exact forwarding, retain the original bytes. See
[compatibility](https://developer.arm.com/dev-docs/open-perception-kit/sdk/compatibility) and [result contracts](https://developer.arm.com/dev-docs/open-perception-kit/sdk/results).

The [Rust API reference](https://docs.rs/open_perception_kit) describes individual
methods; choose the version matching your installed stable crate. From the
configured consumer workspace, build the SDK's offline API documentation with
`cargo doc --package open_perception_kit --no-deps --offline --locked`.
