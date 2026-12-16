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
import semantic from '../../src/features/semantic-segmentation.js';
import {resolveOverlay} from '../../src/overlay-features.js';
import {indexFrame, outputSource, sourceKey} from '../../src/overlay-sources.js';
import {createCoordinateMapper} from '../../src/overlay-drawing.js';
import {createOverlay, loadOverlays, saveOverlays} from '../../src/overlays.js';
import {BitmapEncoding} from '../../src/mask-data.js';

const video = {payloadType: 'FrameContext', detections: [{type: 'VideoFrame', data: {
    uuid: '42', originalWidth: 3, originalHeight: 2, sourceCropLeft: 0,
}}]};
function fixture(pixels = [0, 13, 18, 0, 13, 18], family = 'example-classes') {
    return {payloadType: 'SemanticSegmentationMasks', contentType: 'semanticSegmentation',
        model: 'semantic', labelFamily: family, detections: [{type: 'SemanticSegmentationMask', data: {
            width: 3, height: 2, encoding: BitmapEncoding.Uint8, parentUuid: 'unrelated', pixels: Uint8Array.from(pixels), labelSet: 'test:classes',
            space: {frameId: 42n, width: 3, height: 2, originX: 0, originY: 0, extentWidth: 3, extentHeight: 2},
        }}]};
}
function resolved(layer, frames = [video, layer]) {
    return resolveOverlay(indexFrame({layers: frames}), createOverlay(semantic.id, outputSource(layer)));
}

test('semantic sources are separate from alpha/instance masks and persist styles without frame data', () => {
    const layer = fixture();
    const catalog = new Map([layer, {...layer, model: 'other'}, {...layer, payloadType: 'SegmentationMasks'},
        {...layer, payloadType: 'InstanceSegmentationMasks'}, {...layer, contentType: 'segmentation'}]
        .map(item => [sourceKey(outputSource(item)), outputSource(item)]));
    assert.deepEqual(semantic.discover(catalog).map(source => source.model), ['semantic', 'other']);
    const overlay = createOverlay(semantic.id, outputSource(layer));
    assert.deepEqual(overlay.settings, {opacity: 0.5, classes: {}});
    assert.equal(resolved(layer, [video, {...layer, model: 'other'}]).state, 'waiting');
    let saved;
    const storage = {getItem: () => saved, setItem: (_key, value) => { saved = value; }};
    assert.equal(saveOverlays(storage, [overlay]), '');
    assert.deepEqual(loadOverlays(storage).overlays, [overlay]);
    assert.equal(saved.includes('pixels'), false);
    assert.equal(saved.includes('legend'), false);
});

test('classes come only from mask IDs or saved styles, independently of label family', () => {
    const first = semantic.legend(resolved(fixture()));
    assert.equal(first.entries.length, 3, 'no dataset-specific class inventory is invented');
    assert.deepEqual(first.entries.filter(entry => entry.present).map(({id, label, color}) => ({id, label, color})), [
        {id: 0, label: 'Class 0', color: '#404040'},
        {id: 13, label: 'Class 13', color: '#b85840'},
        {id: 18, label: 'Class 18', color: '#707040'},
    ]);
    assert.equal(first.message, '');
    assert.deepEqual(semantic.legend(resolved(fixture([18, 0, 13, 18, 0, 13]))), first);
    const unknown = semantic.legend(resolved(fixture([0, 255, 19, 0, 255, 19])));
    assert.deepEqual(unknown.entries.filter(entry => entry.present).map(entry => entry.label), ['Class 0', 'Class 19', 'Class 255']);
    assert.equal(unknown.message, '');
    for (const family of ['cityscapes', 'unknown-family', '']) {
        assert.deepEqual(semantic.legend(resolved(fixture([0, 13, 18, 0, 13, 18], family))), first);
    }
    const layer = fixture();
    assert.deepEqual(semantic.legend(resolved(layer)), semantic.legend(resolved(layer)));
});

test('invalid maps fail; repeated valid maps and declared regions need no parent', () => {
    const layer = fixture();
    for (const change of [{width: 0}, {height: -1}, {width: 8193}, {width: 8192, height: 8192},
        {encoding: 0}, {pixels: [0, 1, 2, 3, 4, 5]}, {pixels: new Uint8Array(5)},
        {labelSet: ''}, {space: null}, {voidValue: 256}]) {
        const bad = {...layer, detections: [{type: 'SemanticSegmentationMask', data: {...layer.detections[0].data, ...change}}]};
        const result = resolved(bad);
        assert.notEqual(result.state, 'ready');
        assert.deepEqual(result.masks, []);
        assert.ok(semantic.legend(result).entries.every(entry => !entry.present));
    }
    assert.equal(resolved(layer, [video, video, layer]).state, 'ready');
    assert.equal(resolved(layer, [video, layer, layer]).state, 'ready');
    assert.equal(resolved(layer, [layer]).state, 'ready');
    const empty = resolved({...layer, detections: []});
    assert.equal(empty.state, 'ready');
    assert.ok(semantic.legend(empty).entries.every(entry => !entry.present));
    const zero = resolved(fixture([0, 0, 0, 0, 0, 0]));
    assert.equal(zero.state, 'ready');
    assert.deepEqual(semantic.legend(zero).entries.map(({id, present}) => [id, present]), [[0, true]]);
});

test('colorization preserves opaque class bytes and reuses its surface across redraws', () => {
    const originals = {document: globalThis.document, ImageData: globalThis.ImageData};
    const uploads = [];
    globalThis.document = {createElement: () => ({getContext: () => ({putImageData: image => uploads.push(image)})})};
    globalThis.ImageData = class { constructor(data, width, height) { Object.assign(this, {data, width, height}); } };
    try {
        const layer = fixture();
        const result = resolved(layer);
        const overlay = createOverlay(semantic.id, outputSource(layer));
        const calls = [];
        const ctx = {drawImage: (...args) => calls.push(args), imageSmoothingEnabled: true};
        const mapper = createCoordinateMapper({canvasWidth: 600, canvasHeight: 600, videoWidth: 300, videoHeight: 200});
        const target = {ctx, mapper, overlay};
        const firstCrop = fixture([1, 1, 1, 1, 1, 1]);
        const secondCrop = fixture([2, 2, 2, 2, 2, 2]);
        firstCrop.detections[0].data.space.extentWidth = 1;
        secondCrop.detections[0].data.space.originX = 2;
        secondCrop.detections[0].data.space.extentWidth = 1;
        const multiple = resolved(firstCrop, [firstCrop, secondCrop]);
        assert.equal(multiple.state, 'ready');
        assert.deepEqual(semantic.legend(multiple).entries.map(entry => entry.id), [1, 2]);
        assert.deepEqual(semantic.legend(multiple).presenceLabels, ['Present in masks', 'Absent from masks']);
        semantic.render(target, multiple);
        assert.deepEqual(calls.map(call => call.slice(1)), [[0, 100, 200, 400], [400, 100, 200, 400]]);
        semantic.render(target, multiple);
        assert.equal(uploads.length, 2, 'each current mask raster is reused');
        for (const change of [{frameId: 99n}, {width: 4}, {height: 3}]) {
            const incompatible = structuredClone(secondCrop);
            Object.assign(incompatible.detections[0].data.space, change);
            const rejected = resolved(firstCrop, [firstCrop, incompatible]);
            assert.equal(rejected.state, 'unsupported');
            assert.deepEqual(rejected.masks, []);
            assert.ok(semantic.legend(rejected).entries.every(entry => !entry.present));
            const before = calls.length;
            semantic.render(target, rejected);
            assert.equal(calls.length, before, 'incompatible maps must not composite');
        }
        const bad = {...secondCrop, detections: [{type: 'SemanticSegmentationMask', data: {...secondCrop.detections[0].data, pixels: new Uint8Array(1)}}]};
        assert.equal(resolved(firstCrop, [firstCrop, bad]).items.length, 0);
        assert.equal(resolved(firstCrop, Array(513).fill(firstCrop)).state, 'unsupported');
        uploads.length = calls.length = 0;
        semantic.render(target, result);
        assert.deepEqual(semantic.legend(result).entries.filter(entry => entry.present).map(entry => entry.id), [0, 13, 18]);
        semantic.render(target, result);
        assert.equal(uploads.length, 1);
        assert.equal(ctx.imageSmoothingEnabled, false);
        assert.deepEqual(calls[0].slice(1), [0, 100, 600, 400]);
        assert.deepEqual([...uploads[0].data.slice(0, 12)], [64, 64, 64, 255, 184, 88, 64, 255, 112, 112, 64, 255]);
        semantic.render(target, resolved(fixture([255, 0, 18, 255, 0, 18])));
        assert.equal(uploads.length, 2);
        assert.equal(uploads[1].data[3], 255);

        const settings = {opacity: 0.5, classes: {
            0: {enabled: true, color: '#00ff00', opacity: 0.5},
            13: {enabled: false, color: '#ffffff', opacity: 1},
        }};
        semantic.render(target, result, settings);
        assert.deepEqual([...uploads.at(-1).data.slice(0, 12)], [0, 255, 0, 128, 255, 255, 255, 0, 112, 112, 64, 255]);
        const otherTarget = {...target, overlay: createOverlay(semantic.id, outputSource(layer))};
        semantic.render(otherTarget, result);
        assert.deepEqual([...uploads.at(-1).data.slice(0, 4)], [64, 64, 64, 255]);
        const beforeRedraw = uploads.length;
        semantic.render(target, result, settings);
        semantic.render(otherTarget, result);
        assert.equal(uploads.length, beforeRedraw, 'different overlay styles keep independent caches');
        settings.classes[0].label = 'person';
        semantic.render(target, result, settings);
        assert.equal(uploads.length, beforeRedraw, 'renaming a class does not recolor the mask');
        settings.classes[0].opacity = 0;
        semantic.render(target, result, settings);
        assert.equal(uploads.at(-1).data[3], 0, 'style changes invalidate the paused-frame cache');
        const hidden = resolved(fixture([255, 255, 255, 255, 255, 255]));
        const beforePresence = uploads.length;
        assert.deepEqual(semantic.legend(hidden).entries.map(entry => entry.id), [255]);
        assert.equal(uploads.length, beforePresence, 'presence-only discovery does not allocate a raster');
        semantic.render(otherTarget, hidden);
        assert.deepEqual(semantic.legend(hidden).entries.map(entry => entry.id), [255]);
        assert.deepEqual([...uploads.at(-1).data.slice(0, 4)], [232, 232, 208, 255]);
    } finally {
        for (const [key, value] of Object.entries(originals)) {
            if (value === undefined) delete globalThis[key]; else globalThis[key] = value;
        }
    }
});

test('fresh packets reuse canvas slots, repaint new masks and release unused slots', () => {
    const originals = {document: globalThis.document, ImageData: globalThis.ImageData};
    const canvases = [], uploads = [], draws = [];
    let contexts = 0;
    globalThis.document = {createElement: () => {
        const canvas = {getContext: () => { contexts++; return {putImageData: image => uploads.push(image)}; }};
        canvases.push(canvas);
        return canvas;
    }};
    globalThis.ImageData = class { constructor(data) { this.data = data; } };
    try {
        const target = {ctx: {drawImage: canvas => draws.push(canvas)},
            mapper: {display: {x: 0, y: 0, width: 300, height: 200}},
            overlay: createOverlay(semantic.id, outputSource(fixture()))};
        const packet = count => {
            const layers = Array.from({length: count}, (_, index) => fixture(Array(6).fill(index)));
            return resolved(layers[0] || {...fixture(), detections: []}, layers);
        };
        semantic.render(target, packet(2));
        const next = packet(2);
        semantic.render(target, next);
        assert.equal(canvases.length, 2);
        assert.equal(contexts, 2);
        assert.equal(uploads.length, 4, 'new mask objects repaint reused canvases');
        assert.deepEqual(draws, [canvases[0], canvases[1], canvases[0], canvases[1]]);
        semantic.render(target, next);
        assert.equal(uploads.length, 4, 'unchanged mask objects reuse their pixels');
        semantic.render(target, packet(3));
        assert.equal(canvases.length, 3);
        semantic.render(target, packet(1));
        semantic.render(target, packet(2));
        assert.equal(canvases.length, 4, 'shrinking drops unused slots');
        semantic.render(target, packet(0));
        semantic.render(target, packet(1));
        assert.equal(canvases.length, 5, 'empty results release every slot');
        assert.equal(contexts, canvases.length);
    } finally {
        for (const [key, value] of Object.entries(originals)) {
            if (value === undefined) delete globalThis[key]; else globalThis[key] = value;
        }
    }
});

test('class preferences round trip, migrate opacity-only settings and reject malformed saved styles', () => {
    assert.deepEqual(semantic.validateSettings({opacity: 0.3}), {opacity: 0.3, classes: {}});
    const overlay = createOverlay(semantic.id, outputSource(fixture()));
    overlay.settings.classes = {0: {enabled: false, color: '#123456', opacity: 0.4}};
    let saved;
    const storage = {getItem: () => saved, setItem: (_key, value) => { saved = value; }};
    assert.equal(saveOverlays(storage, [overlay]), '');
    assert.deepEqual(loadOverlays(storage).overlays, [overlay]);
    assert.deepEqual(createOverlay(semantic.id).settings.classes, {}, 'new overlays do not share preferences');
    for (const classes of [null, [], 'invalid', {'4294967296': {enabled: true, color: '#ffffff', opacity: 1}},
        {'01': {enabled: true, color: '#ffffff', opacity: 1}},
        {0: {enabled: 'false', color: '#ffffff', opacity: 1}},
        {0: {enabled: true, color: 'red', opacity: 1}},
        {0: {enabled: true, color: '#ffffff', opacity: 1.1}}]) {
        assert.equal(semantic.validateSettings({opacity: 0.5, classes}), null);
    }
    const legend = semantic.legend(resolved(fixture()), overlay.settings, outputSource(fixture()));
    assert.deepEqual(legend.entries[0], {id: 0, label: 'Class 0', color: '#123456', opacity: 0.4, enabled: false, present: true});
    assert.deepEqual(semantic.legend({}, overlay.settings).entries, [{...legend.entries[0], present: false}]);
    overlay.settings.classes[0].label = 'person';
    assert.equal(saveOverlays(storage, [overlay]), '');
    assert.deepEqual(loadOverlays(storage).overlays, [overlay]);
    assert.equal(semantic.legend({}, overlay.settings).entries[0].label, 'person');
    assert.equal(semantic.legend(resolved(fixture())).entries[0].label, 'Class 0', 'names are local to each overlay');
    for (const label of [null, 7, 'x'.repeat(81)]) {
        assert.equal(semantic.validateSettings({opacity: 0.5, classes: {0: {...overlay.settings.classes[0], label}}}), null);
    }
    const cleared = semantic.validateSettings({opacity: 0.5, classes: {0: {...overlay.settings.classes[0], label: '  '}}});
    assert.equal(cleared.classes[0].label, undefined);
    assert.equal(semantic.legend({}, cleared).entries[0].label, 'Class 0');
    const trimmed = semantic.validateSettings({opacity: 0.5, classes: {0: {...overlay.settings.classes[0], label: ' person '}}});
    assert.equal(trimmed.classes[0].label, 'person');
});

test('wide little-endian labels, explicit void and crop placement use SDK semantics', () => {
    const layer = fixture();
    const data = layer.detections[0].data;
    const pixels = new Uint8Array(8);
    const view = new DataView(pixels.buffer);
    view.setUint32(0, 0, true);
    view.setUint32(4, 0xf2345678, true);
    Object.assign(data, {width: 2, height: 1, pixels, encoding: BitmapEncoding.Uint32LE, voidValue: 0,
        space: {frameId: 42n, width: 6, height: 4, originX: 1, originY: 1, extentWidth: 3, extentHeight: 2}});
    const result = resolved(layer, [layer]);
    assert.equal(result.state, 'ready');
    assert.deepEqual(semantic.legend(result).entries.map(item => item.id), [0xf2345678]);
    const original = {document: globalThis.document, ImageData: globalThis.ImageData};
    const uploads = [], draws = [];
    globalThis.document = {createElement: () => ({getContext: () => ({putImageData: image => uploads.push(image)})})};
    globalThis.ImageData = class { constructor(data) { this.data = data; } };
    try {
        const target = {ctx: {drawImage: (...args) => draws.push(args)}, overlay: createOverlay(semantic.id, outputSource(layer)),
            mapper: {display: {x: 0, y: 100, width: 600, height: 400}}};
        semantic.render(target, result);
        assert.deepEqual(draws[0].slice(1), [100, 200, 300, 200]);
        assert.equal(uploads[0].data[3], 0);
        assert.equal(uploads[0].data[7], 255);
        const other = {...layer, detections: [{type: 'SemanticSegmentationMask', data: {...data, voidValue: null}}]};
        semantic.render(target, resolved(other, [other]));
        assert.equal(uploads.at(-1).data[3], 255, 'shared bytes with another void declaration do not reuse stale alpha');
        assert.deepEqual(semantic.legend(resolved(other, [other])).entries.map(item => item.id), [0, 0xf2345678]);
    } finally {
        for (const [key, value] of Object.entries(original)) {
            if (value === undefined) delete globalThis[key]; else globalThis[key] = value;
        }
    }
});

test('wide class discovery is bounded before building a legend or raster', () => {
    const output = fixture();
    const pixels = new Uint8Array(4097 * 4);
    const view = new DataView(pixels.buffer);
    for (let index = 0; index < 4097; index++) view.setUint32(index * 4, index, true);
    Object.assign(output.detections[0].data, {width: 4097, height: 1, encoding: BitmapEncoding.Uint32LE, pixels});
    const result = resolved(output, [output]);
    assert.equal(result.state, 'unsupported');
    assert.match(result.message, /Too many classes/);
    assert.deepEqual(semantic.legend(result).entries, []);
});

test('unchanged 512-mask output reuses validation and class discovery across style changes', () => {
    let reads = 0;
    const first = fixture([1, 1, 1, 1, 1, 1]);
    const layers = Array.from({length: 512}, () => {
        const layer = fixture([1, 1, 1, 1, 1, 1]);
        const pixels = layer.detections[0].data.pixels;
        Object.defineProperty(layer.detections[0].data, 'pixels', {get() { reads++; return pixels; }});
        return layer;
    });
    const index = indexFrame({layers});
    const overlay = createOverlay(semantic.id, outputSource(first));
    const initial = resolveOverlay(index, overlay);
    assert.equal(initial.masks.length, 512);
    const firstReads = reads;
    assert.ok(firstReads > 0);
    for (let i = 0; i < 10; i++) {
        overlay.settings.classes[1] = {enabled: true, color: '#123456', opacity: i / 10};
        const again = resolveOverlay(index, overlay);
        assert.equal(again.masks, initial.masks);
        assert.equal(again.present, initial.present);
        semantic.legend(again);
    }
    assert.equal(reads, firstReads, 'redraw/style/legend resolution performs no repeated mask reads');
    const next = resolveOverlay(indexFrame({layers}), overlay);
    assert.notEqual(next.masks, initial.masks);
    assert.ok(reads > firstReads, 'a new output identity revalidates metadata');
    const changed = fixture([2, 2, 2, 2, 2, 2]);
    assert.deepEqual([...resolveOverlay(indexFrame({layers: [changed]}), overlay).present], [2]);
});
