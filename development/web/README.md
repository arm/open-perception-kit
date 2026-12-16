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

# WebUI rendering features

## Browser capture

The **Unmute Mic** and **Cam** controls request audio and video independently and share one
send-only WebRTC connection to `opksrc` on port 8003 (or `OPK_CONFIG.micWsPort`).
Both controls use the existing `pipeline_state.microphone` flag, which indicates
that `opksrc` is present. Turning off one device releases its tracks without
closing the other device; turning off both closes the connection. Permission
denial affects only the requested device. Control disconnect and page exit
release all capture devices.

The microphone action switches between **Unmute Mic** and **Mute Mic**; muting
releases its capture tracks, and unmuting requests capture again. Playback uses
**Unmute Audio** / **Mute Audio** independently. Icons reflect the current muted
state. Controls wrap within the sidebar. Normal on/off state needs no extra status
line; permission requests, connection progress and errors still appear beneath
the controls.

Offers are serialized: adding or removing a device while an answer is pending
queues a new offer after that answer. The receiver must support repeated offers,
optional audio/video media sections, and explicit `capture` flags for stopped devices.
The native receiver supports Opus audio and VP8 video with independent fallback
to silence and black frames. Re-enabling a device reuses its session transceiver
with a replacement track. Stopping capture releases the hardware but retains a
send-only SDP section so older GStreamer receivers can resume the same pad.
Use localhost or an SSH tunnel; HTTPS support is outside this change.

## Visual design

The entire WebUI uses [Wafer](https://github.com/Arm-Debug/design-system) as its
visual source of truth: semantic colors and surfaces, Lato/Cousine typography,
spacing, control sizes, corner radii, focus, and interaction states. The system
light/dark preference is used automatically. An embedding can force a theme with
`data-theme="light"` or `data-theme="dark"` on `body`.

`content/style.css` is the single application stylesheet, not a skin over legacy
styles. UI icons are official Lucide SVG assets, rendered as CSS masks with
`currentColor`. Native buttons, selects, inputs, and the modal dialog retain
their keyboard behavior. Small visibility switches and right-side disclosure
arrows remain in the overlay list.

Model, overlay and per-class switches share one compact Wafer-token track, thumb
and travel distance. Their larger hit area remains keyboard- and pointer-operable,
with the same focus, checked and disabled presentation in both themes.

### Design assets

`npm run vendor` is the sole owner of the checked-in Wafer CSS/fonts and Lucide
SVG snapshot. It requires Node 22+, npm, Git, and GitHub CLI access to the design
system repository. It builds Wafer 2.0.2 at the pinned commit and verifies the
Lucide 1.61.0 package integrity before staging assets and original notices.
Normal builds and runtime are offline with respect to these assets; no CDN or
GitHub Packages credentials are needed by the browser, container build, or CI.

The only upstream CSS adjustment normalizes invalid multi-family `@font-face`
descriptors in Wafer 2.0.2 to single family names. Token values and typography
classes remain upstream-owned. The adjustment is recorded in `vendor/wafer/NOTICE`.

Product-specific exceptions are limited to video/canvas pixel geometry and user
visualization colors, resizable panel dimensions stored in pixels by
`layout-resize.js`, viewport breakpoints, one/two-pixel borders and focus outlines,
animation timing, native control rendering, and the OPK logo. Wafer has no tokens
for these contracts. They are owned here; revisit them when upstream supplies
corresponding patterns. Canvas annotation colors are data, not UI status colors.

## Overlay controls

Open **Overlays** (the layers button beside the video) to edit the default overlays,
or choose **Add overlay…** for another visualization.
The panel stays open while you use model switches and other controls. Only the
Overlays button hides it; Escape still cancels an open add/edit dialog.
Choose a rendering feature in **Show**, then configure its controls. A single source is selected automatically
and shown as **From YOLO26n** (using the actual model or producer name). When
several sources match, a **From** dropdown lets you choose.

With no saved overlay preferences, supported outputs create enabled, editable
overlays when their real producer identities first arrive. Each source gets its
own row, including models enabled later. Defaults show detection boxes, movement
trails, classifications, camera contact, gaze, performance text and supported
mask features. Tracker boxes are not added alongside detector boxes; add
**Tracked objects** explicitly for that presentation. OCR and circular markers
remain explicit choices. Inference regions appear automatically in stage colors
when metadata matches the displayed frame. Saved inference-region entries are
ignored; these outlines are independent of the configurable overlay list.
For configurable overlays, styles, visibility and removal use the same controls as
manually added overlays. A source is initialized only once: removing its row does
not recreate it on later frames, reconnects or reloads. Existing saved lists,
including empty lists, retain their exact configuration.

Supported features are available in **Show** even before their metadata arrives.
Configure an overlay's color and opacity while its model is disabled. It waits
until you enable the model and matching output
appears. A waiting overlay binds once to the single compatible source discovered
in this connection, using its real metadata identity. If multiple sources match,
it shows **Choose a source** instead of guessing; open its row and use **Change source…**.
OCR always requires an explicit source choice, even when only one compatible
output is available, because generic boxes/classifications do not identify an OCR task.
After binding, it never silently switches to another producer. Saved and unsaved
styles survive discovery, including while the editor is open.

Duplicate source names get only the smallest distinguishing metadata qualifier
needed. Full metadata is available in collapsed **Details** in the editor and
saved cards. Missing metadata is marked as not provided, never replaced with
guessed camera or producer names.

Each overlay is a single-line **feature · source** row with its own visibility
switch and an always-visible trash button for one-click removal. Click the row
title (or use Enter/Space) to expand its controls, status, and metadata below it.
Expanded rows stay open when metadata arrives or another overlay is added/removed.

The row uses a neutral Wafer surface and a small swatch of the selected overlay
color. Waiting and unsupported sources use a neutral swatch and secondary title
text; their status is also written out. An available source with no detections
retains its swatch color. Visibility is independent of source availability. Long
titles stay on one line with an ellipsis; hover for the full title and status.

In saved overlay rows, range and color controls preview immediately and save when
the adjustment is committed (`change`), rather than rewriting saved images on each
`input` event. Other row actions save immediately. Choose **Change source…** to edit the source.
Each editor starts from that overlay's saved selection, so cancelled choices do
not carry into another overlay. The editor applies
changes only when submitted; Cancel or Escape discards them. Background replacement
and semantic class maps draw before annotations; within each group, overlays draw in list order, with
later entries on top. Adding overlapping features deliberately draws each one;
they never implicitly change each other's settings.

These controls affect browser drawing only. Decorations already encoded into
the video by server-side `opkosd` cannot be hidden by browser controls. The standard
browser presets, including `full-onnx-yuv`, omit that native stage so every default
decoration can be edited here. Custom pipelines using native drawing should omit
it when using browser overlays.

## Features and metadata

The UI selects a visualization, not a wire payload type. A feature can consume
multiple related payloads, and one payload can support multiple features.

| Feature | Inputs and presentation |
| --- | --- |
| Bounding boxes | `BoxDetections` or `ObjectTracks`: rectangular boxes and labels. |
| Circular markers | `BoxDetections` or `ObjectTracks`: circles centered on the selected regions. |
| Tracked objects | `ObjectTracks` plus optional related `TrackTraces`: independently controlled **Boxes** and **Trails**, both enabled by default. |
| Movement trails | `TrackTraces`: trajectories without boxes. |
| Classifications | `Classifications`: explicitly declared categorical or recognized-text results; `PersonPresences`: explicit PERSON/NON-PERSON decisions with optional raw-score diagnostics. |
| Gaze | `GazeMeasurements` with finite degree-angle pairs and an explicit subject observation ID. Exactly one spatially valid `BoxDetection` or `ObjectTrack` supplies the arrow's center. |
| Camera contact | `CameraContacts` plus the uniquely referenced box/track subject. Explicit outcomes determine style: dashed for no contact, solid for contact. Unavailable results have no marker. |
| Performance text | `PerformanceMeasurements`: numeric timings and FPS formatted as combined pipeline text; producer and scope IDs keep metric histories independent of labels and order. |
| Background replacement | `SegmentationMasks` declaring `BackgroundOpacity` and an explicit image region: graded background opacity over the original video. |
| Semantic segmentation | `SemanticSegmentationMasks` with declared label namespace, encoding, image region and optional void value; per-class controls and displayed-mask presence. |
| Instance segmentation | `InstanceSegmentationMasks` with binary membership and declared image regions; contrasting outlines and optional boxes/class/confidence labels. |
| OCR | Explicitly selected recognized-text `Classifications` with `BoxDetections` subjects, or a `BoxDetections` source directly; explicit geometry and independent text/region controls. |
| Inference region | Every valid `InferenceRegion`: a stage-colored effective rectangle for the displayed frame, labelled by stage and ROI/Full frame. No metadata hold or visibility switch. |

`FrameContext` supplies video geometry rather than a selectable visualization.

Classification candidate order is explicit in the list; coordinate fields no
longer encode rank. Label-set identity is retained separately from display text.
Contact/presence use their explicit SDK payload roots.
Person-presence decisions require explicit `observed_image` coverage and are
centered within it, with an outline when smaller than the display. Missing or
invalid coverage draws no verdict. Producer names, subjects and configured ROIs
never substitute for the image actually assessed. Declared subjects still require
unique valid resolution. Generic image classifications outline their observed
area and label its source-pixel rectangle; absent coverage is labelled unknown.
Audio and unlocalized subjectless lists retain their normal presentation.
Tiny regions retain the outline if the label cannot fit.

Gaze subjects use `subject_id`, independently of derivation parents and persistent
track IDs. Duplicate subjects are ambiguous even if one has invalid geometry.
Missing/invalid subjects and unavailable/non-finite angles produce no arrow;
measured zero remains distinct from unavailable. The projection uses unmirrored
image axes (positive yaw left, positive pitch up near forward gaze). Gaze selection
and subject eligibility use the SDK root and explicit subject references.

Box and trace geometry carries its own source-image basis. The decoder resolves
crop-local/normalized coordinates before rendering; neither derivation parents
nor the first frame record select a box's coordinate space. Unplaceable geometry
is omitted from overlays and reported as unavailable in the output panel.

Decoding requires the existing `perception-frame-results+base64` encoding and
an exact or compatible SDK identity: the same SDK name and major version.
Different names or major versions are rejected; schema digests are diagnostic,
not compatibility gates. Intermediate unreleased SDK 1.0 snapshots must still be
rebuilt together, as described in the [schema policy](../../schemas/perception/README.md#compatibility-model).
Invalid/incompatible matched packets clear current
drawing; live-channel decode failures also show a metadata error. Unknown payload families are not decoded by the current
typed adapter. Only registered rendering features appear in **Show**; decoding
a payload does not imply that a renderer is registered for it.

## Source identity and lifecycle

Primary selections match payload family, engine, model,
inference element, label family, and producer instance/component/implementation.
They do not depend on payload order, detection count, or per-frame object IDs.
Repeated payloads with identical provenance (for example, per-face crop iterations)
form one selectable source. Missing identity fields are not inferred.

Preferences are stored per browser origin under `opk-overlays:v3`:

```json
{
  "featureId": "tracked-objects",
  "selection": {"primary": {"...": "existing full source selector"}},
  "enabled": true,
  "settings": {"boxes": true, "trails": true, "shape": "rectangle", "color": "#ff3030", "opacity": 1}
}
```

Frames, resolved relationships, and inference mask bytes are never persisted.
New setups also store `defaultSources`, the source keys already considered for
defaults, so removals persist while newly discovered producers get their own rows.
Records without that field retain the existing manually configured behavior.
Selected background images are saved locally as bounded raster data in the overlay
settings. Settings load/save failures show a notice and leave in-memory controls
usable. Invalid saved entries are skipped with a notice.

Before a source is known, `selection.primary` is `null`. That waiting selection
survives reloads. Its full source descriptor is saved when uniquely discovered;
no producer names or identifiers are invented in advance. Features whose renderer
is unsupported still cannot be added as working overlays.

- **Ready**: the feature's inputs are available in the latest metadata frame; inference regions instead require the currently displayed frame's matched metadata.
- **Ready · no results**: the selected payload arrived but contains no results.
- **Partial**: related data is missing. Tracked-object boxes can still draw while
  waiting for trails; subject-linked markers without valid subjects are omitted.
- **Ambiguous**: several related candidates match. Only unambiguous items draw;
  the resolver never picks an arbitrary first candidate.
- **Unsupported**: the feature or semantic interpretation is unsupported.
- **Hidden**: the source is present, but the user unchecked the overlay.
- **Waiting for source**: configuration remains, but no matching primary payload
  exists in the latest metadata frame. Drawing follows the [overlay timing](#overlay-timing) below.
- **Choose a source**: an unbound overlay has multiple compatible observed sources
  and needs an explicit choice. Once selected, normal source matching applies.
- **Waiting for matching video metadata**: the inference-region overlay has no
  current displayed match. Independent discovery or retained metadata cannot make it ready.

Discovery remembers source descriptors until metadata disconnects; empty results
do not remove options. Disconnect clears live frames and discovery, while saved
overlays remain. Reloads and pipeline restarts resume a feature only when the same
primary identity returns. There is no pipeline UUID in this contract: a different
pipeline reusing all the same identity fields is indistinguishable.

Saved and draft sources remain selectable while editing, even if unavailable.
Discovering more sources reveals **From** without changing the selection or draft
styles. Presentation labels never change the full source key.

### Migration to explicit presentation

The first load without a v3 record migrates `opk-overlays:v2`, retaining explicit
renderers, producer selectors, order, visibility and settings while dropping
retired selector fields. A notice explains the change; the previous record remains
as a backup. Failed writes leave migrated overlays usable in memory. Unknown
features remain visible as unsupported. Earlier payload roots are not relabelled
through semantic tags.

The existing circular-marker feature ID is retained for saved selections. Both
circle and rectangle features accept typed boxes; tracked objects expose an
explicit **Shape** choice, defaulting to rectangle. A semantic label never changes
the renderer or shape.

## Relationships and geometry

`indexFrame()` builds output, payload-family, producer, object-ID, and
tracker/session/track-identity indexes once per incoming frame. Entries retain all candidates,
including ambiguous identities. Discovery caches only descriptors; indexes are
replaced on the next message and cleared on disconnect.

- Tracked-object trails join by the explicit `(trackerId, sessionId, trackId)` identity,
  independently of display/provenance fields. Duplicate identities remain ambiguous;
  the trail's last sample must agree with the current track observation.
  Model names, engine labels, and label families are not relationship keys.
  Missing trail history gives a partial result; producer metadata is not required for this join. Multiple
  matching trails are ambiguous and omitted. No browser-side history is invented.
- Gaze and camera contact join `subject_id` (decoded as `subjectUuid`) to a unique
  box or track observation's `ObjectMeta.id`, independently of whether that
  geometry is visibly drawn. Derivation `parent_id` and persistent track IDs are
  not fallback subjects. Missing, ambiguous or invalid subject geometry is omitted.
- The persistent full selector still determines which primary output the user
  chose. It is intentionally separate from semantic relationship keys.

### Overlay timing

Rendering normally uses WebRTC metadata matched to the displayed frame's RTP timestamp.
When frame metadata is missing, most overlays retain their last matched results
for up to 100 ms from the first missing frame; further misses do not extend this
window. Fresh results replace them immediately, including valid empty detections.
Invalid matched packets and video resets clear retained results. Editing an overlay
preserves the shared frame and any existing hold deadline; its new source is
resolved against that frame. Legends follow the retained overlays. During a hold,
video continues advancing, so boxes, masks and other annotations can lag moving
objects. The 100 ms limit starts at the first miss, not at the retained frame's
timestamp; expiry occurs on the next drawing callback. This reduces flicker but
does not guarantee alignment. There is no fallback to the independently arriving
metadata stream. Browsers without
`requestVideoFrameCallback` do not render overlays. The independent metadata
channel still supplies discovery and inspection before video is connected.
UI and image-loading redraws reuse the same drawing state, including any active
overlay hold. Geometry
prefers `FrameContext` video dimensions, otherwise received video dimensions. The
mapper scales source-image coordinates into the contained video rectangle; it
does not apply a new crop/letterbox transform. Producers must supply coordinates
in that source-image space.

Inference regions are the exception to the hold: they disappear on the first
unmatched frame, while other features retain the existing 100 ms window. Their
labels use the displayed match, never the independently
arriving discovery frame. Presentation and image-loading redraws cannot
revive a held ROI. A paused matched frame remains valid without a wall-clock
expiry. Invalid matched packets, stream resets, metadata disconnect and Stop
clear the region; a later valid match is required to draw it again.

## Inference region

Every producer's valid inference region is drawn automatically in its stage color, before,
during and after editing. These outlines are not configurable entries in the
overlay list. Old saved ROI visibility/style entries are ignored; other saved
overlays are unchanged. Drawing never changes the runtime crop or sends an input
request. Each model's ROI disclosure, the editing outline and the metadata outline
share a color keyed by `(producerId, inferId)`, not by model name or list position.
Assignments stay stable through card rebuilds, reordering and reconnects within
the page session. Stage labels distinguish multiple producers; labels at the same origin
are stacked, using space on the other side of the anchor when the preferred direction fills.

Each outline is its producer's effective IREG snapshot for the displayed
frame, including frames where inference was inactive or skipped. It is not an
acknowledged configuration value or proof that inference executed. The label is
**ROI** for an explicitly configured region and **Full frame** only when the
payload explicitly declares the default. Missing or invalid data does not become
a full-frame selection.

The decoder validates the region's unique producer and packet-local
`FrameContext` reference. Duplicate ROI producers or source observation IDs fail
closed. Drawing requires that validation and the region's explicit source-pixel
rectangle and frame dimensions. Neither the first frame record nor the browser's
encoded dimensions substitute for its coordinate basis. The existing mapper
places it inside the contained video image; the outline and label are clipped
there, not into display letterboxing. Width and height are independent. Canvas
backing pixels follow device-pixel ratio while drawing coordinates remain CSS
pixels. The current video presentation is unmirrored; no arbitrary CSS-transform
interpretation is added by this feature.

Rendering uses the existing full metadata source identity, not a pipeline-input
control path. An addressable control target does not make ambiguous IREG metadata
renderable. No ROI configuration, editing draft or frame geometry is persisted
by this overlay.

### Editing the runtime region

Turn on **Edit ROIs** to enable editing. It starts off on each page load; with it
off, outlines remain visible, coordinates are read-only, and Reset is disabled.
Turning it on does not change any runtime ROI. All currently matched, uniquely
addressable regions get handles, including regions whose model cards are collapsed.

Expand **Region of interest** inside a model card to inspect that stage's ROI.
The disclosure shows the stage identifier and its outline color; its accessible
label and tooltip include the exact pipeline-relative target. **Coordinates**
is a separate, initially collapsed section, and the source size is shown above it.
ROI is a generic video-inference parameter on each `opkinfer`, not a YOLO-specific
or pipeline-wide crop. Selecting another stage edits only that stage's ROI;
other producers' outlines remain visible. Only one stage's coordinate panel is
expanded at a time. Opening another stage collapses the previous one and reads
the new stage's own value; late replies cannot replace another stage's fields.
Card rebuilds preserve the active controls and focus; removing a stage clears its
editor and editing handles. Opening or re-expanding the editor reads
the current runtime value; it
does not reset a configured startup region. X, Y, Width and Height always use
source pixels, including normalized configurations resolved with native endpoint
rounding. Full frame shows `(0, 0, source width, source height)`; unavailable state
leaves the fields empty rather than inventing defaults. Invalid numbers, rectangles
outside the source, fractional pixel values and selections rounding to zero
pixels have associated field errors and are not sent.

- Moving or resizing the rectangle sends an update on pointer release. Numeric
  changes send when a field loses focus or Enter is pressed. Each request carries
  the current configuration ID; pixel SETs also carry source dimensions in
  `expectedSource`. GET forbids that guard and full-frame Reset omits it.
  There is no separate Apply.
- **Reset** immediately sends `null`, restoring full frame.
- Clicking or dragging a region selects its stage. If several regions or handles
  overlap at the pointer and none is selected, a color-coded menu asks which stage
  to select. The chosen ROI stays selected across moves and resizes: drag its
  interior to move it, even inside an overlap. Right-click opens the selector to
  choose another ROI; clicking empty image space clears the selection.
  Arrow keys, Home/End and Enter operate the menu; Escape or clicking outside
  dismisses it without changing the ROI or the existing selection. Stale menus
  close on source/layout changes; source changes clear the selection.
- Collapsing a stage's panel discards unfinished edits; the global editing mode
  and other regions' handles remain available.
  Escape also collapses it and returns focus to the stage's ROI summary, unless
  another dialog is open. Collapsing does not undo updates
  already sent.
- Drag the rectangle's interior to move it, or a white handle to resize it.
  Clicking outside does not create another rectangle. There is no aspect lock;
  the numeric fields provide keyboard equivalents.

While editing, every available region has white handles. The selected stage's
rectangle shows its current settings and local changes; its matching metadata outline is temporarily suppressed,
without changing other producers' overlays. Collapsing restores
their normal metadata-driven rendering. The editable rectangle uses a separate,
temporary interactive canvas; the regular OSD never captures input. A newly
selected drag waits for fresh runtime readback. Releasing before that readback,
disabling editing, or losing valid geometry cancels the gesture without replay.
Disabling editing never resets a runtime ROI or undoes an already-sent update.
Accepted
configuration affects subsequent frames, not the already-displayed image: while
paused the editor can show new settings while that image remains unchanged.
Pointer capture follows a drag outside the image; pointer cancellation restores
the pre-gesture draft. Layout changes or missing matching metadata cancel an
active gesture. A change of target, configuration, source dimensions or producer
identity discards the stale draft and requires fresh readback. Stop and control
disconnect also clear readiness; reconnect may query but never replays a SET.

Editing requires a supporting, connected control service, current ROI readback,
known negotiated video dimensions and stable PAUSED/PLAYING state. READY permits
readback but not editor mutation. Numeric editing does not require an RTP match.
Pointer editing additionally requires a currently matched, uniquely validated
IREG for the selected output identity, with the same source dimensions and a
visible video. A unique control path does not disambiguate duplicate metadata
producers. The source is the current stream, not a historical captured frame;
dimension guards do not distinguish a same-size camera replacement.

Pointer mapping inverts the existing centered `object-fit: contain` image
rectangle using canvas CSS bounds. DPR affects backing pixels, not coordinates;
encoded dimensions determine display fit, never source-pixel units. The normal
presentation is unmirrored. A shared ancestor's horizontal CSS reflection is
supported because video, effective OSD and draft reflect together. Video-only
transforms, rotation, skew, perspective and other custom transforms disable
pointer editing rather than guessing. Numeric editing remains available. PAUSED
uses the actual last decoded video frame instead of an older screenshot so
matched metadata and the visible image retain the same basis.

Another client's changed reports trigger fresh readback while the editor is idle;
they do not overwrite an unfinished edit or assume report ordering. Only one editor request is in flight, with
the latest completed local edit sent next; older acknowledgements cannot replace
newer field values. Failed updates discard queued edits and query current settings
once, preserving the error. A failed query leaves editing disabled until fresh
readback; **Retry** appears if a manual readback retry is needed. No failed or disconnected write is automatically retried. The shared
browser client tracks at most eight input requests,
with a ten-second reply deadline, and ignores late or retired-connection replies.
Uncorrelated legacy `control_error` messages never settle an arbitrary input request.
Unsafe JavaScript configuration IDs are rejected rather than rounded.

An unacknowledged update shows **Outcome unknown** only in the affected stage's
editor for its current configuration. Disconnect does not clear that warning;
a successful GET for the same target and configuration does. Switching stages
does not show another stage's warning. A fresh connected inventory retires warnings
for configurations or targets that are no longer current, without replaying a SET.

Only presentation preferences are stored in `opk-overlays:v3`. Runtime ROI values,
numeric drafts, gesture state and pending requests are never written to browser
storage. No startup, reconnect or reload automatically writes a runtime region.

## Plugin contract

Plugins are ordinary checked-in modules under `src/features/`, registered in
`OVERLAY_FEATURES` in `src/overlay-features.js`. They do not modify metadata or
load external code. `defineFeature` in `src/overlay-feature.js` shares source
lookup, the default palette, and control validation. Each module owns its matching,
semantic resolution, rendering, and optional default overrides.

| Member | Contract |
| --- | --- |
| `id`, `label` | Stable saved feature ID and friendly Show label. |
| `controls` | Native checkbox, color, range, select, or local image descriptors. |
| `renderOrder` | Optional numeric drawing priority (default `0`); backgrounds use `-1`. Stable list order is preserved within a priority. |
| `defaults` | Default settings object, or function receiving the source descriptor (an empty object before a source is known). |
| `validateSettings(settings)` | Return normalized settings, or `null` for invalid saved data. |
| `discover(catalog)` | Return compatible primary descriptors from the observed-source Map. Match semantic requirements as well as family, and support empty payloads. Also used for unique, one-time binding of waiting overlays. |
| `requiresExplicitSource` | Optional flag: always offer a source picker when candidates exist and never auto-bind a pending overlay. Used by OCR, whose payload types are shared with other tasks. |
| `requiresFreshMatch` | Optional flag: the dispatcher requires explicit `displayedFrameMatched: true` and a frame before resolving/drawing. Status uses the displayed index rather than the live discovery index. Used by inference regions; other features retain the shared hold. |
| `resolve(index, selection, settings)` | Resolve inputs and relationships within the supplied frame, which may be retained during a metadata gap. Return `state`, `message`, `items`, and feature-specific resolved data. |
| `render(target, resolved, settings)` | Draw resolved data. Target supplies canvas/context, video, mapper, shared layout state, time, `displayedFrameMatched`, and the owning overlay for resource caching. |
| `renderAnnotations(target, resolved, settings)` | Optional annotation pass for raster features, drawn at priority `0` after backgrounds. The resolved inputs and opacity are shared with `render`; stable overlay order applies within each priority. |
| `release(overlay)` | Optional, idempotent cleanup of frame-owned resources. Called when hidden, removed, rebound, disconnected, or unavailable, even when `render` is skipped. Do not remove saved styles or user-owned images. |
| `legend(resolved, settings)` | Optional `{entries: [{id, label, color, present}], message}` for the expanded row. Uses displayed-frame results; controls retain their DOM nodes across frames. |
| `classControls` | Optional native control descriptors for legend entries that also supply `enabled` and `opacity`. The feature validates per-ID overrides in `settings.classes`; presence and mask data are never saved. |

The editor offers registered working features even before discovery. The host
keeps unbound selections waiting; plugin resolvers receive selected sources.
The dispatcher knows only the plugin contract and overlay order. Feature-specific associations belong in the
resolver; reusable geometry/drawing belongs in `overlay-drawing.js`. A new plugin
module can be imported into the registry without changing the editor or dispatcher.

`renderOsd` and `resolveOverlay` accept an optional context containing
`displayedFrameMatched`, defaulting to false. `client-osd.js` owns this state;
only `video-frame-results` establishes a fresh match. Its exported
`getDisplayedFrameIndex()` returns a borrowed, read-only index for that current
match, or `null` immediately on a miss/reset, even while other overlays still
draw a retained frame. Callers must re-query rather than caching it as a current
geometry basis. Discovery events never make this getter current.
A matched index does not make every payload usable: callers still resolve their
explicit source and require its validated geometry.

Panoptic segmentation requires its own agreed rendering contract; that meaning
cannot be inferred from generic bitmap bytes.

## Semantic segmentation

Choose **Semantic segmentation** and select its source, then adjust **Opacity**
(initially 50%). Expand the row for the class list. Classes are discovered from
the selected source's mask IDs, or restored from saved per-class preferences.
Each compact row contains a visibility switch, numeric label such as **Class 7**,
color picker, and opacity slider.
Click a class name to enter a local display name (up to 80 characters), then press
Enter or move focus away to save it. Clear the field to restore **Class 7**-style
numeric labels. Names are saved per overlay and survive reloads; they never
change the class IDs or incoming metadata. Spaces around a name are trimmed.
**Reset labels** restores all names in that overlay to their numeric defaults,
preserving colors, opacity, and visibility; the reset is saved immediately.
Hover the name for its ID and **Present in masks** or **Absent from masks** status. Presence
follows the displayed mask's metadata, including the [overlay hold](#overlay-timing), even when the overlay or class is hidden. **Unavailable**
means there is no valid matched output, rather than asserting the class is absent. Controls
retain class-specific accessible labels without visible field labels.
Rows are ordered by ID. Observed rows stay available when temporarily absent,
until the list is rebuilt; no complete model class inventory is assumed.

Class opacity multiplies the master overlay opacity: 50% class opacity and 50%
overlay opacity produce 25% effective opacity. Switching a class off makes its
pixels transparent, revealing the original video (or overlays underneath).
Class settings can be edited even while the model or overlay is disabled.
Color/range adjustments preview immediately and save on `change`; switches save
immediately. Incoming frames update presence without rebuilding the controls or
interrupting keyboard focus. Preferences are independent for each overlay.

The renderer has no dataset-specific class names or palettes. Metadata contains
class IDs and an explicit label-set namespace, but no class-name dictionary or colors.
Default colors are generated deterministically from the numeric IDs; they convey
neither class meaning nor confidence. `labelFamily` remains part of source
identity but does not select a browser-side lookup table. Class names in ONNX
model metadata are not currently carried in FrameResults. Previously saved
per-class colors, visibility, and opacity still apply to their IDs.

Only the payload's optional `voidValue` is transparent and excluded from observed
classes. Neither `0` nor `255` is implicitly void. This is a class map, not an opacity mask.

Rendering accepts tightly packed `Uint8` or little-endian `Uint32LE` class maps
per selected source, each with a valid `ImageSpace` and a shared label set. Each grid spans its declared region;
its resolution need not equal the source dimensions. No derivation parent selects
placement. Grid dimensions are bounded to 8192 per side and 16,777,216 pixels,
with at most 4096 distinct non-void classes/preferences across the source. Sources
are bounded to 512 masks and 16,777,216 total samples, including cached rasters.
Any invalid member rejects the source rather than showing misleading partial
coverage. Valid maps draw in publication order at their own positions; the legend
combines their classes and makes no absence claim outside those masks.
Nearest-neighbor placement respects crop
origins and extents without reapplying model-input letterboxing.

The mask and presence indicators share the [overlay timing](#overlay-timing):
unmatched frames briefly retain both; expiry and resets clear them. Fresh empty
payloads clear the mask and remain successful empty results. Independent live
metadata only discovers sources. Colorized pixels are cached per overlay and
invalidated when its mask or class styles change. Source, visibility, order,
master opacity, and per-class names/visibility/color/opacity are saved; class maps and
presence are transient. Existing opacity-only preferences load with default
class styles. Instance masks and background-replacement masks remain separate
features and cannot bind to a semantic overlay.

Semantic validation and class discovery reuse the immutable indexed output, so
paused redraws, legends and style changes do not rescan its masks. A new output
is validated again. Both semantic and instance overlays zero and discard their
frame-owned canvases on hide, removal, missing sources and disconnect; re-enabling
or reconnecting rebuilds from available metadata. Valid paused frames keep their
rasters. Empty collections still release resources without computing color styles.

## Instance segmentation

Choose **Instance segmentation** to show separate objects from an
`InstanceSegmentationMasks` source. It reuses the semantic feature's compact
class switches, colors, opacity, editable names, and **Reset labels**. Preferences
remain independent per overlay and source. No dataset-specific labels are built
in. Class IDs are optional unsigned values through `4294967295`. Absence displays
as **Unclassified**, not class zero. The saved UI key `-1` retains unclassified
style preferences; it is not written back as a metadata class ID.

Each instance requires a `Uint8` bitmap containing only `0` and `1`:
`0` is outside the object, and `1` is foreground at the configured class opacity.
It is neither a per-pixel class ID nor an alpha byte. Empty all-zero masks do not
draw or mark their class present. Each nonempty mask has a contrasting one-grid-
pixel outline, so touching objects of the same class are distinguishable.
**Boxes and labels** (enabled by default) adds each object's white bounding box, class
name, available confidence, and frame-local number (`#1`, `#2`, ...), when a box is
provided. Missing boxes do not suppress masks. Numbers follow payload
order and may change every frame; they are not tracking identities.

The class's selected color fills its masks. Black or white outlines are chosen
for contrast with that color. Later visible instances in payload order overwrite
earlier ones where their foreground pixels overlap; alpha does not accumulate
per overlapping mask. Hiding a class reveals any visible instance underneath.
The final raster is blended using the master opacity. Class opacity also applies
to its boxes and labels, and label changes do not invalidate cached mask pixels.

All masks for a source must declare the same source-frame identity/dimensions and
compatible class namespaces. Their grids and crop regions may differ. Bitmap
`ImageSpace` is authoritative for placement; optional boxes are annotations with
their own declared units/space, not mask placement transforms. Boxes are projected
and clipped for drawing. Optional confidence must be finite and within `[0,1]`.
The renderer rejects the selected source's
entire mask set when an item is malformed, rather than displaying a misleading
partial result. It supports at most 512 masks and 67,108,864 total mask pixels per
source/frame, checked before scanning pixel values. This aggregate budget is
separate from the unchanged per-bitmap limits (8192 per side, 16,777,216 pixels)
and applies the same per-image bound to the display-pixel composition surface. Binary validation and
compositing remain bounded even when many large masks are supplied.
One complete pixel pass validates binary membership and finds the foreground
bounds. Those bounds limit compositing work; the supplied annotation box never
limits validation.

Drawing uses nearest-neighbor scaling inside the contained video rectangle.
Raster and annotations share the [overlay hold and clearing rules](#overlay-timing).
Mask validation is cached per immutable indexed output, and one composite
canvas and reusable scratch raster are cached per overlay. Native canvas
destination-out/source-over composition makes later membership replace earlier
pixels without accumulating opacity, including for differently sized crop grids.
Composition uses the displayed video dimensions and device-pixel ratio rather
than source-image resolution, so fine crop grids are not prematurely downsampled.
Resize and DPR changes invalidate the raster cache even on a paused frame.
Displays exceeding 8192 pixels per side or 16,777,216 composition pixels use a
proportionally reduced intermediate surface; pixel-exact rendering above that
budget would require tiled composition. Source-frame dimensions describe a
coordinate basis and do not determine the intermediate allocation.

## OCR

Choose **OCR**, then explicitly select **From**:

- A `Classifications` source supplies `RecognizedText` records with no categorical
  namespace/ID. Each `subject_id` must uniquely identify a current-frame
  `BoxDetections` object. Recognition geometry comes from the assessment's valid
  `observed_image`, which can be smaller than the detector's box. The subject
  establishes the relationship and region confidence, not replacement coverage.
  Missing/invalid coverage is reported and omitted, never inferred from that box,
  derivation parents, configured ROI, candidate coordinates or array order.
  Only the selected recognition source contributes text.
- A `BoxDetections` source supplies regions directly. Its optional `text` field
  is displayed when populated; otherwise the view is region-only. This mode
  does not borrow results from another classification source.

The OCR feature uses these schema payload types and object relationships.
Shared source identity retains provenance fields. Generic box/classification producers can
also be selected intentionally. When a pending overlay discovers outputs, use
**Change source…** to choose one rather than automatically binding to the first.

**Regions** and **Recognized text** are independently enabled by default.
Nonempty text gets a solid region outline and a white-on-dark label above the
region, or below it when necessary. Empty text uses a dashed outline without
inventing a recognition result. Labels and outlines stay inside the contained
video rectangle; regions are not filled. **Color** affects outlines, **Opacity**
affects the overlay, and **Text size** selects a fixed screen-pixel font size.
OCR text is bounded to 512 Unicode code points before layout, and labels are
ellipsized to the available width. Whitespace is collapsed for the single-line overlay;
the full original text remains available in the inference panel and copy output.
Text is drawn as data, never evaluated as HTML.
Fitted labels are reused between redraws of the same matched frame. A new frame,
display width, font size, or text/score selection refits them; each overlay retains
only its current layout.

**Region confidence** and **Text confidence** are independent and off by default.
The region score comes from the box; the text score comes from its linked
recognition candidate. Enabling both shows, for example,
`ABC 1234 · Region: 80.0% · Text: 96.3%`. Either score can be shown without the
recognized string or region outline. Zero scores are retained even for empty
recognized text; absent/ambiguous text scores never fall back to a region score.
A detector-only source has only the region score. Long recognized strings are
shortened first to leave room for requested scores. Existing saved **Confidence**
settings enable both controls, unless a new explicit choice is already saved.
In EXPKITS-1443, the text score is the mean retained-character probability after
CTC decoding, not a calibrated probability that the entire string is correct.

The supported geometry is a finite, positive axis-aligned box with explicit image
space and units. Crop-local and normalized boxes are projected before rendering;
no `FrameContext` parent lookup or dimension heuristic is used. The OCR parser exports
axis-aligned envelopes, not its internal rotated quads; rotated/perspective
regions are not inferred from axis-aligned boxes. Missing or duplicate subject
objects omit the affected regions. Multiple recognition records/candidates for
one region retain an unlabelled outline and report ambiguity rather than choosing
arbitrary text when their valid assessed areas agree. Coverage validation examines
all records before selecting a representative, independently of record order.
Malformed geometry/text/scores are omitted with status feedback;
outputs exceeding 4096 records are rejected.

OCR follows the shared [overlay hold and clearing rules](#overlay-timing).
Orphan recognition results never become floating labels. Preferences
persist per selected source/overlay; recognized strings and frame relationships
are not saved. For detector regions that remain visible while recognition is
disabled, add a separate detector-bound OCR overlay and disable **Regions** on
the recognition overlay to avoid duplicate outlines.
See [mask representation](../../docs/arch/perception.md#mask-representation) for
the shared SDK contract used by the overlay validators.

## Background replacement

Select **Background replacement**, then choose **Solid color** or **Local image**.
Images use a centered cover crop and retain their aspect ratio. The selected color
fills transparent image areas and is the fallback while an image loads, if it fails
to decode, or when no image is selected. **Clear image** removes the saved image.
PNG, JPEG and WebP inputs up to 10 MiB and 40 megapixels are accepted. They are
resized to a maximum side of 1920 pixels and encoded locally, capped at 2 MB of
saved data. Nothing is uploaded. Browser storage quotas can still prevent saving;
the normal save-failure notice then applies and the image works for this session.

The renderer requires one tightly packed `Uint8` mask explicitly declaring
`BackgroundOpacity`, without model-input letterboxing. Its `ImageSpace` determines
placement independently of parent IDs and compositing strings. Cropped masks
cover only their declared region within the contained video rectangle, leaving
the surrounding video and display letterboxing untouched. Missing, ambiguous,
invalid or oversized masks draw nothing. The existing browser resource limit is
8192 per dimension and 16,777,216 samples; it is not a wire-format limit.

Mask bytes are **background opacity**: `0` keeps the video, `255` replaces it,
and intermediate values blend continuously. `RvmParser` converts foreground alpha
with `round(255 * (1 - clamp(alpha, 0, 1)))` and rejects non-finite values. The
browser applies no binary threshold; the Opacity control multiplies this alpha.
The existing native `opkosd` replacement path still uses its binary mask threshold
of 150. Omit that native replacement when testing browser backgrounds.

The compositor uses the original video colors, not RVM's separate inferred
foreground-color tensor. Its mask follows the shared [overlay timing](#overlay-timing),
including retention during metadata gaps. Hiding/removing the overlay, expiry,
fresh empty results and video resets reveal the original video. Those transitions
release mask/composite canvases and frame-pixel references, while retaining the
overlay's decoded user image and saved settings for re-enabling. Replacing/clearing
an image drops its old decoded resource; removing its owner permits collection.

## Module responsibilities

Model registration exposes `providedOutputs` and `availableInputs` as
`{payloadType, producerId}` references. `requiredInputs` additionally names each
`consumerId` and `inputId`. The input selector offers compatible observed upstream
producers and sends `model_inputs` with the full binding array. An empty producer
ID is unconnected; unavailable and ambiguous sources are not substituted.
Declarations describe capability, not whether a producer ran on the current frame.

Audio classifications reference separate `AudioWindows` observations via
`subject_id`. The decoder resolves each packet-local reference into a typed
`subject`, keeping generic classification validation independent of audio fields.
Windows carry logical source/session identity, continuity segment, processing rate,
exact sample bounds and optional media PTS. Missing or ambiguous subjects are invalid.
The inference panel and copied text show the analyzed window; empty candidates
replace the previous keyword with "No candidates". Invalid audio context is shown
as unavailable, without a spatial-subject fallback. These assessments follow the
same retention and source-stop/reset lifecycle as VAD/turn output.

Decoded layers distinguish available observations, successful empty collections
and invalid data. Unsupported/malformed payload entries are reported separately;
invalid outputs do not become valid zero measurements or empty successes. Audio
source buffers, VAD windows and turn assessments are decoded by payload root,
retaining nullable probabilities/decisions, zero PTS and discontinuity markers.
VAD/turn windows remain mono 16 kHz regardless of the original buffer rate.

- `src/frame-results.js`: generated SDK decoding, payload family/provenance, and
  item adaptation. Both detector and tracker outputs remain available.
- `src/overlay-sources.js`: source identities, concise labels, current-frame indexes.
- `src/overlay-features.js`: registry, lookup, resolution dispatch, and status text.
- `src/overlay-feature.js`: shared feature contract, palette, and explicit subject lookup.
- `src/features/`: individual rendering features.
- `src/features/segmentation.js`: shared mask metadata validation and generic class preferences, colors, and legends for semantic/instance features.
- `src/overlay-drawing.js`: coordinate mapping and drawing primitives.
- `src/osd-renderer.js`: ordered dispatch and isolated canvas state; overlay opacity
  multiplies the renderer's alpha.
- `src/overlays.js`: validated feature records, per-source defaults, persistence, one-time source
  binding, and v2-to-v3 saved-selection migration.
- `src/client-osd.js`: discovery, native dialog, overlay list, and control binding.

## Validation

From the repository root, in the OPK development container:

```sh
./scripts/opksink-web.sh test
./scripts/opksink-web.sh generate
./scripts/opksink-web.sh check
```

Tests cover discovery, relationship ambiguity, independent Boxes/Trails controls,
source/style isolation, hidden-subject geometry, migration/validation, concise
labels, editing during discovery, plugin registration, decoder behavior, and
disconnect notifications.
Foundation tests use non-drawing fixture plugins. Tests under `tests/features/`
exercise individual registered features, so feature commits remain independently
testable.

Inference-region coverage checks automatic multi-producer outlines, explicit source dimensions
with unrelated frame contexts, contained full-frame/crop outlines, independent
extents, DPR scaling and invalid/duplicate packet references. Client-OSD tests
drive its event listeners through first miss, 99/100 ms expiry, independent
discovery, style redraw, paused video, resets and unsupported frame-callback
browsers. These Node DOM/canvas doubles verify dispatch and geometry, not actual
browser rasterization or live WebRTC alignment.

The **ROI editor** Playwright tests add real Chromium checks. The live test uses
the existing native smoke pipeline, actual control sockets and RTP-matched
WebRTC metadata; it covers pixel readback without startup writes, automatic numeric
and gesture updates, immediate Reset, single-rectangle editing and paused frames,
keyboard focus, collapsing/reopening, reconnect, Stop and reload. A separate controlled
fixture checks non-square source/encoded bases, CSS reflection, cancellation,
external reports, queued edits, per-stage colors, card reordering, independent
model-stage targets, late replies after switching stages, stale revisions and server rejection.
A controlled overlap test covers global enable/disable, all-region hit testing,
keyboard selection, repeated moves after resizing an overlapping ROI, delayed
readback, stale menus and mid-gesture cancellation. It is not live-stream
evidence. Run the existing owner inside the development container:

```sh
npm --prefix .github/scripts/quick-start-smoke ci --ignore-scripts --no-audit --no-fund
.github/scripts/quick-start-smoke/node_modules/.bin/playwright install --with-deps --only-shell chromium
OPK_SMOKE_NATIVE=1 OPK_SMOKE_ROI='{"x":0.1,"y":0.2,"width":0.7,"height":0.6}' \
  .github/scripts/quick-start-smoke/node_modules/.bin/playwright test \
  --config .github/scripts/quick-start-smoke/playwright.config.js --grep 'ROI editor'
```

`OPK_SMOKE_ROI` modifies only a temporary copy of the checked-in smoke pipeline
to exercise the existing `opkinfer.roi` startup property. The original pipeline
and model artifacts are reused. The native-mode supervisor retains EOF-driven
shutdown; host mode discovers the current checkout's container and published
ports through the quick-start environment. Screenshots and traces stay in the smoke owner's ignored
test-results directory.
Host mode forwards `OPK_SMOKE_ROI` to the container when set. Both modes compare
startup readback using canonical units and source-pixel endpoint rounding.

The semantic feature tests cover zero/unknown IDs, palette stability, malformed
maps, declared image-space geometry, source isolation, and cached colorization. The controlled
Chromium test in `.github/scripts/quick-start-smoke/smoke.spec.js` checks actual
canvas pixels at DPR 2, nearest-neighbor boundaries, display letterboxing,
matched-frame clearing, per-class alpha/color, uninterrupted control focus, and
saved opacity/visibility/class preferences. Run it through
that directory's Playwright configuration with `--grep 'semantic class maps'`.
Instance coverage checks binary foreground, overlapping and same-class masks,
outlines, frame-local labels, optional unsigned/wide class IDs, aggregate limits, independent
class preferences, and clearing. Run its browser test with `--grep 'instance masks'`.
OCR coverage checks explicit selection, subject-ID joins, missing/ambiguous data,
Unicode and literal markup, confidence semantics, label placement/clipping,
displayed-frame clearing, and persisted controls. Run its browser test with
`--grep 'OCR overlays'`. Wire fixtures follow the BoxDetections/Classifications
contract in the current runtime; a live OCR pipeline requires its supported
geometry/subject semantics and compatible producer/browser SDK identities.

In the browser, configure Tracked objects and toggle Boxes/Trails independently.
Select a tracker through Bounding boxes and verify no trails draw. Add a separate
Movement trails feature and verify its visibility does not change other overlays.
Exercise add/edit/cancel/remove, keyboard focus, one-to-many source discovery,
reload, disconnect/reconnect, missing subjects, and unsupported metadata. Run a live
pipeline to inspect alignment: synthetic tests do not establish WebRTC timing.
Also add a feature before its source exists, reload, and then introduce one or
several compatible sources: only an unambiguous discovery may bind automatically.

For the EXPKITS-1553 flicker regression, run the browser test with
`--grep 'background replacement retains graded masks'`. It paints real alpha-mask
pixels across more than ten minutes of simulated presentation time, checking the
99/100 ms hold boundary, late fresh results, independent live metadata, empty and
invalid results, and stream resets. WebRTC unit coverage separately verifies exact
RTP matching through timestamp wrap, late arrival, cache expiry and overflow.
This qualifies the bounded-hold fix from PR #283; it does not prove live MacBook
timing or eliminate flicker when metadata gaps exceed the hold window. A live
RVM/WebRTC run and the reporter's demo remain necessary for that assessment.
