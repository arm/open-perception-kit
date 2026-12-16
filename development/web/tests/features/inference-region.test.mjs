/*
 * SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

import assert from 'node:assert/strict';
import test from 'node:test';
import feature, {inferenceRegionOverlays} from '../../src/features/inference-region.js';
import {featureFor, resolveOverlay, overlayStatus} from '../../src/overlay-features.js';
import {indexFrame} from '../../src/overlay-sources.js';
import {render, select} from '../overlay-test-utils.mjs';
import {roiColor} from '../../src/roi-presentation.js';

const region = (data = {}, producer = 'selected') => ({payloadType: 'InferenceRegion',
    producer: {instanceId: producer, component: 'gstreamer/opkinfer', implementation: 'inference-region'},
    detections: [{type: 'InferenceRegion', data: {spatialValid: true, explicitlyConfigured: true,
        frameId: '7', frameWidth: 640, frameHeight: 480, x: 160, y: 120, width: 320, height: 120, ...data}}]});
const fresh = {displayedFrameMatched: true};

test('ROI outlines use stable distinct stage colors and labels independently of metadata order', () => {
    assert.equal(featureFor(feature.id), feature);
    const first = {...region(), inferElementId: 'first'}, second = {...region({}, 'other'), inferElementId: 'second'};
    const index = indexFrame({layers: [first, second]});
    const overlays = inferenceRegionOverlays(index);
    assert.equal(overlays.length, 2);
    assert.ok(overlays.every(overlay => overlay.enabled));
    assert.notEqual(overlays[0].sourceLabel, overlays[1].sourceLabel);
    assert.deepEqual(feature.controls, []);
    const calls = render(index.frame, overlays, 640, 480, 640, 480, fresh).calls;
    const drawn = calls.filter(call => call.rect);
    assert.equal(drawn.length, 2);
    assert.equal(new Set(drawn.map(box => box.color)).size, 2);
    assert.ok(drawn.every(box => box.alpha === 1));
    const reversed = indexFrame({layers: [second, first]});
    const reversedBoxes = render(reversed.frame, inferenceRegionOverlays(reversed), 640, 480, 640, 480, fresh).calls.filter(call => call.rect);
    assert.deepEqual(reversedBoxes.map(box => box.color), drawn.map(box => box.color).reverse());
    const labelsDrawn = calls.filter(call => call.text);
    assert.equal(labelsDrawn[1].y - labelsDrawn[0].y, 17, 'coincident regions keep separate stage labels');
    assert.deepEqual(inferenceRegionOverlays(index, {producerId: 'selected', inferId: 'first'}).map(overlay => overlay.selection.primary.inferElementId), ['second']);
    assert.equal(inferenceRegionOverlays(index, {producerId: 'selected', inferId: 'other'}).length, 2);
});

test('explicit ROI basis wins over the first FrameContext and uses contained CSS coordinates at DPR 2', () => {
    const selected = region();
    const unrelated = {payloadType: 'FrameContext', detections: [{type: 'VideoFrame',
        data: {uuid: '99', originalWidth: 100, originalHeight: 100}}]};
    const frame = {layers: [unrelated, region({x: 0}, 'other'), selected]};
    const overlay = select(feature.id, selected);
    const ctx = render(frame, [overlay], 1000, 480, 1280, 960, {...fresh, dpr: 2});
    const [box] = ctx.calls.filter(call => call.rect);
    assert.deepEqual(box, {rect: [340, 120, 320, 120], color: roiColor({producerId: 'selected'}), alpha: 1});
    assert.deepEqual(ctx.transform, [2, 0, 0, 2, 0, 0]);
    assert.equal(ctx.canvas.width, 2000);
    assert.equal(ctx.canvas.height, 960);
    // Different source/encoded dimensions must not introduce model letterboxing a second time.
    assert.equal(render(frame, [overlay], 640, 480, 0, 0, fresh).calls.length, 0);
});

test('coincident bottom-edge labels stack upward without overlapping or leaving the image', () => {
    const index = indexFrame({layers: [region({y: 470, height: 10}), region({y: 470, height: 10}, 'other')]});
    const labels = render(index.frame, inferenceRegionOverlays(index), 640, 480, 640, 480, fresh).calls.filter(call => call.text);
    assert.equal(labels.length, 2);
    assert.equal(labels[0].y - labels[1].y, 17);
    assert.ok(labels.every(label => label.y >= 0 && label.y + 13 <= 480));
});

test('three coincident middle labels use both sides when the preferred side fills', () => {
    const index = indexFrame({layers: ['a', 'b', 'c'].map(producer => region({
        x: 40, y: 40, width: 40, height: 10, frameWidth: 160, frameHeight: 90,
    }, producer))});
    const labels = render(index.frame, inferenceRegionOverlays(index), 160, 90, 160, 90, fresh).calls.filter(call => call.text);
    assert.equal(labels.length, 3, 'all three labels fit in the image');
    const positions = labels.map(label => label.y).sort((a, b) => a - b);
    assert.ok(positions.every(y => y >= 2 && y + 15 <= 90));
    assert.ok(positions.slice(1).every((y, i) => y - positions[i] >= 17), 'chips do not overlap');
    assert.ok(labels[2].y < labels[0].y, 'the third chip uses the free space above the anchor');
});

test('default full-frame and independent crop extents draw only in the contained video image', () => {
    const full = region({x: 0, y: 0, width: 640, height: 480, explicitlyConfigured: false});
    const overlay = select(feature.id, full);
    const ctx = render({layers: [full]}, [overlay], 800, 800, 640, 480, fresh);
    assert.deepEqual(ctx.calls.find(call => call.rect).rect, [0, 100, 800, 600]);
    assert.deepEqual(ctx.clips, [[0, 100, 800, 600]], 'the border cannot spill into display letterboxing');
    assert.equal(ctx.calls.find(call => call.text).text, 'Full frame');
    const cropped = region({width: 64, height: 240});
    const crop = render({layers: [cropped]}, [overlay], 800, 800, 640, 480, fresh);
    assert.deepEqual(crop.calls.find(call => call.rect).rect, [200, 250, 80, 300]);
    assert.deepEqual(crop.calls.find(call => call.dash).dash, []);
    assert.equal(crop.calls.find(call => call.text).text, 'ROI');
    overlay.enabled = false;
    assert.deepEqual(render({layers: [full]}, [overlay], 800, 800, 640, 480, fresh).calls, []);
});

test('dispatcher requires an explicit fresh match, while boxes retain their ordinary rendering', () => {
    const roi = region();
    const boxes = {payloadType: 'BoxDetections', detections: [{type: 'Rect', data: {x: 0, y: 0, width: 10, height: 20}}]};
    const overlays = [select(feature.id, roi, {label: false}), select('bounding-boxes', boxes)];
    const frame = {layers: [roi, boxes]};
    assert.equal(render(frame, overlays, 640, 480, 640, 480, fresh).calls.filter(call => call.rect).length, 2);
    assert.equal(render(frame, overlays).calls.filter(call => call.rect).length, 1);
    assert.equal(render(frame, overlays, 640, 480, 640, 480, {displayedFrameMatched: 'true'})
        .calls.filter(call => call.rect).length, 1);
    const index = indexFrame(frame);
    const stale = resolveOverlay(index, overlays[0]);
    assert.equal(overlayStatus(index, overlays[0], null, stale), 'Waiting for matching video metadata');
    overlays[0].enabled = false;
    assert.equal(overlayStatus(index, overlays[0], null, stale), 'Hidden');
    assert.equal(resolveOverlay(indexFrame(null), overlays[0], fresh).state, 'waiting');
});

test('missing, invalid and duplicate ROI never become a default full-frame border', () => {
    const selected = region();
    const overlay = select(feature.id, selected);
    for (const changed of [{spatialValid: false}, {spatialValid: undefined}, {frameWidth: undefined},
        {frameHeight: 0}, {width: NaN}, {width: 0}, {x: -1}, {x: 500}, {height: Infinity},
        {explicitlyConfigured: null}, {explicitlyConfigured: false}]) {
        const bad = region(changed);
        assert.deepEqual(render({layers: [bad]}, [overlay], 640, 480, 640, 480, fresh).calls, []);
    }
    for (const layers of [[], [{...selected, status: 'invalid'}], [selected, selected]]) {
        assert.deepEqual(render({layers}, [overlay], 640, 480, 640, 480, fresh).calls, []);
    }
});
