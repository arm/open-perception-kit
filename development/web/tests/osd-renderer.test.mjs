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
import {calculateContainedRect, createCoordinateMapper, findVideoFrame} from '../src/overlay-drawing.js';
import {defineFeature} from '../src/overlay-feature.js';
import {OVERLAY_FEATURES} from '../src/overlay-features.js';
import {renderOsd} from '../src/osd-renderer.js';
import {indexFrame} from '../src/overlay-sources.js';
import {OpacityMeaning} from '../src/mask-data.js';
import {render, select} from './overlay-test-utils.mjs';

test('source geometry is mapped into the contained video rectangle', () => {
    const perception = {layers: [{detections: [{type: 'VideoFrame', data: {originalWidth: 640, originalHeight: 480}}]}]};
    assert.deepEqual(findVideoFrame(perception), {originalWidth: 640, originalHeight: 480});
    assert.deepEqual(calculateContainedRect(1000, 500, 500, 500), {x: 250, y: 0, width: 500, height: 500});
    const mapper = createCoordinateMapper({canvasWidth: 1000, canvasHeight: 500, videoWidth: 500, videoHeight: 500, perception: {layers: []}});
    assert.deepEqual(mapper.point(250, 250), {x: 500, y: 250});
    assert.equal(mapper.lengthX(100), 100);
    const withMetadata = createCoordinateMapper({canvasWidth: 640, canvasHeight: 480, videoWidth: 1280, videoHeight: 960, perception});
    assert.deepEqual(withMetadata.point(320, 240), {x: 320, y: 240});
});

test('dispatcher isolates source, order, style and visibility without knowing the plugin', () => {
    const plugin = defineFeature({id: 'test-dispatch', label: 'Test', accepts: () => true,
        render({ctx}, resolved, settings) {
            ctx.strokeStyle = settings.color;
            ctx.strokeRect(resolved.items[0].data.x, 0, 10, 20);
        }});
    OVERLAY_FEATURES.push(plugin);
    try {
        const first = {payloadType: 'TestPayload', model: 'first', detections: [{data: {x: 1}}]};
        const second = {...first, model: 'second', detections: [{data: {x: 2}}]};
        const overlays = [select(plugin.id, first, {color: '#ff0000', opacity: 0.25}), select(plugin.id, second, {color: '#00ff00', opacity: 0.75})];
        const frame = {layers: [second, first]};
        const context = render(frame, overlays);
        assert.deepEqual(context.calls, [
            {rect: [1, 0, 10, 20], color: '#ff0000', alpha: 0.25},
            {rect: [2, 0, 10, 20], color: '#00ff00', alpha: 0.75},
        ]);
        assert.equal(context.globalAlpha, 1);
        assert.equal(render(frame, []).calls.length, 0);
        overlays[0].enabled = false;
        overlays[1].settings.opacity = 0;
        assert.equal(render(frame, overlays).calls.length, 0);
        overlays[0].enabled = true;
        assert.equal(render({layers: [second]}, overlays).calls.length, 0);
        assert.equal(render(null, overlays).calls.length, 0);
        // Background plugins run first even when added after annotations.
        const background = {...plugin, id: 'test-background', renderOrder: -1};
        OVERLAY_FEATURES.push(background);
        try {
            overlays[1].enabled = true;
            overlays[1].settings.opacity = 1;
            overlays[1].featureId = background.id;
            assert.deepEqual(render(frame, overlays).calls.map((call) => call.rect[0]), [2, 1]);
        } finally { OVERLAY_FEATURES.pop(); }
    } finally { OVERLAY_FEATURES.pop(); }
});

test('raster annotations follow all backgrounds and retain source, opacity and overlay order', () => {
    const results = new Map();
    const raster = defineFeature({id: 'test-raster', label: 'Raster', accepts: () => true, renderOrder: -1,
        render({ctx}, resolved) {
            results.set(resolved.output.source.model, resolved);
            ctx.calls.push({phase: 'raster', model: resolved.output.source.model, alpha: ctx.globalAlpha});
        },
        renderAnnotations({ctx}, resolved) {
            assert.equal(resolved, results.get(resolved.output.source.model), 'both passes share one resolution');
            ctx.calls.push({phase: 'annotations', model: resolved.output.source.model, alpha: ctx.globalAlpha});
        }});
    const background = {...raster, id: 'test-background-only', renderAnnotations: undefined};
    OVERLAY_FEATURES.push(raster, background);
    try {
        const first = {payloadType: 'TestPayload', model: 'first', detections: []};
        const second = {...first, model: 'second'};
        const annotated = select(raster.id, first, {opacity: 0.4});
        const plain = select(background.id, second);
        for (const overlays of [[annotated, plain], [plain, annotated]]) {
            const ctx = render({layers: [first, second]}, overlays);
            assert.deepEqual(ctx.calls.map(call => call.phase), ['raster', 'raster', 'annotations']);
            assert.deepEqual(ctx.calls.slice(0, 2).map(call => call.model), overlays.map(overlay => overlay.selection.primary.model));
            assert.deepEqual(ctx.calls.at(-1), {phase: 'annotations', model: 'first', alpha: 0.4});
            assert.equal(ctx.globalAlpha, 1);
        }
        annotated.enabled = false;
        assert.deepEqual(render({layers: [first, second]}, [annotated, plain]).calls.map(call => call.phase), ['raster']);
        annotated.enabled = true;
        annotated.settings.opacity = 0;
        assert.deepEqual(render({layers: [first, second]}, [annotated, plain]).calls.map(call => call.phase), ['raster']);
    } finally { OVERLAY_FEATURES.splice(-2); }
});

test('mask rasters release on hide, missing source, removal and disconnect, independently per overlay', () => {
    const original = {document: globalThis.document, window: globalThis.window, ImageData: globalThis.ImageData, Image: globalThis.Image};
    const canvases = [];
    const images = [], imageDraws = [];
    let uploads = 0;
    const context = {setTransform() {}, clearRect() {}, save() {}, restore() {}, fillRect() {},
        drawImage(image) { if (images.includes(image)) imageDraws.push(image); },
        createImageData: (width, height) => ({data: new Uint8ClampedArray(width * height * 4)}),
        getTransform: () => ({a: 1}), putImageData() { uploads++; }};
    globalThis.document = {createElement: () => {
        const canvas = {width: 0, height: 0, getContext: () => context};
        canvases.push(canvas);
        return canvas;
    }};
    globalThis.window = {devicePixelRatio: 1};
    globalThis.ImageData = class { constructor(data) { this.data = data; } };
    globalThis.Image = class { constructor() { images.push(this); this.complete = true; this.naturalWidth = this.naturalHeight = 1; } };
    try {
        for (const [feature, payloadType, type, slots] of [
            ['semantic-segmentation', 'SemanticSegmentationMasks', 'SemanticSegmentationMask', 1],
            ['instance-segmentation', 'InstanceSegmentationMasks', 'InstanceSegmentationMask', 2],
            ['background-replacement', 'SegmentationMasks', 'SegmentationMask', 2],
        ]) {
            canvases.length = 0;
            images.length = imageDraws.length = 0;
            const first = {payloadType, model: 'first', detections: [{type, data: {
                width: 1, height: 1, encoding: 1, pixels: new Uint8Array([1]), classId: 1, labelSet: 'test',
                meaning: OpacityMeaning.BackgroundOpacity,
                space: {frameId: 1n, width: 4, height: 4, originX: 0, originY: 0, extentWidth: 4, extentHeight: 4},
            }}]};
            const second = {...first, model: 'second'};
            const overlays = [select(feature, first, {boxes: false}), select(feature, second, {boxes: false})];
            if (feature === 'background-replacement') {
                for (const overlay of overlays) Object.assign(overlay.settings, {background: 'image', image: 'data:image/png;base64,AAAA'});
            }
            overlays[0].settings.classes = {1: {label: 'saved', enabled: true, color: '#123456', opacity: 1}};
            const settings = structuredClone(overlays[0].settings);
            const canvas = {clientWidth: 4, clientHeight: 4, width: 4, height: 4, getContext: () => context};
            const video = {videoWidth: 4, videoHeight: 4};
            const index = indexFrame({layers: [first, second]});
            const draw = (frame = index, current = overlays) => renderOsd(canvas, video, frame, current);
            draw();
            assert.equal(canvases.length, slots * 2);
            const initial = [...canvases], beforePause = uploads;
            draw();
            assert.equal(uploads, beforePause, 'paused valid metadata reuses rasters');
            overlays[0].enabled = false;
            draw();
            assert.ok(initial.slice(0, slots).every(value => value.width === 0 && value.height === 0));
            assert.ok(initial.slice(slots).every(value => value.width > 0 && value.height > 0));
            assert.deepEqual(overlays[0].settings, settings);
            overlays[0].enabled = true;
            draw();
            assert.equal(canvases.length, slots * 3, 're-enable redraws only the released overlay');
            if (feature === 'background-replacement') {
                assert.equal(images.length, 2, 'release preserves each overlay’s decoded user image');
                assert.ok(imageDraws.includes(images[0]));
            }
            const restored = canvases.slice(-slots);
            draw(indexFrame({layers: [second]}));
            assert.ok(restored.every(value => value.width === 0 && value.height === 0));
            draw();
            const removed = canvases.slice(-slots);
            draw(index, [overlays[1]]);
            assert.ok(removed.every(value => value.width === 0 && value.height === 0));
            draw(indexFrame(null));
            assert.ok(canvases.every(value => value.width === 0 && value.height === 0));
            draw(indexFrame({layers: [first, second]}));
            assert.ok(canvases.slice(-2 * slots).every(value => value.width > 0 && value.height > 0));
            for (const overlay of overlays) overlay.settings.classes = new Proxy({}, {
                ownKeys() { throw new Error('empty masks must not compute a style signature'); },
            });
            draw(indexFrame({layers: [{...first, detections: []}, {...second, detections: []}]}));
            assert.ok(canvases.every(value => value.width === 0 && value.height === 0));
            for (const overlay of overlays) overlay.settings.classes = {};
            const beforeFresh = uploads;
            draw();
            assert.ok(uploads > beforeFresh, 'empty results discard frame pixels; the next frame uploads afresh');
            if (feature === 'background-replacement') {
                assert.equal(images.length, 2);
                assert.equal(overlays[0].settings.image, settings.image);
                assert.equal(overlays[0].settings.background, 'image');
            }
        }
    } finally {
        for (const [key, value] of Object.entries(original)) {
            if (value === undefined) delete globalThis[key]; else globalThis[key] = value;
        }
    }
});
