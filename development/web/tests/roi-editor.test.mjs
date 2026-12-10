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
import {roiErrors, roiPixels, pixelsToRoi, pointerPosition, dragRegion, hitRegion} from '../src/roi-geometry.js';
import {RoiEditorState, displayedRegion} from '../src/roi-editor-state.js';
import {indexFrame} from '../src/overlay-sources.js';

const target = {elementPath: ['nested', 'infer'], port: 'roi'};
const source = {available: true, width: 65, height: 47};
const value = {x: .25, y: .25, width: .5, height: .5};
const port = {target, supported: true, version: '1.0.0', configurationId: 1, value, source,
    outputIdentity: {producerId: 'infer', inferId: 'stage'}};
const models = capability => [{inputPorts: [capability]}];
const playing = {state: 'PLAYING', pending: '', busy: false};

test('ROI fields validate without clipping and round normalized endpoints like native geometry', () => {
    assert.deepEqual(roiPixels(value, source), {x: 16, y: 12, width: 33, height: 23});
    assert.deepEqual(roiPixels(null, source), {x: 0, y: 0, width: 65, height: 47});
    for (const [key, number] of [['x', -1], ['y', NaN], ['width', 0], ['height', Infinity], ['width', 1e-30]])
        assert.ok(roiErrors({...value, [key]: number}, source)[key]);
    assert.ok(roiErrors({...value, x: .9}, source).width);
    assert.ok(roiErrors({x: 0, y: 0, width: 1.5, height: 1, units: 'pixels'}, source).width);
    for (const rect of [{x: 16, y: 12, width: 33, height: 23}, {x: 64, y: 46, width: 1, height: 1}]) {
        const normalized = pixelsToRoi(rect, 'normalized', source);
        assert.deepEqual(roiErrors(normalized, source), {});
        assert.deepEqual(roiPixels(normalized, source), rect);
    }
});

test('pointer inversion accounts for contain bars, CSS scale and shared horizontal mirroring, independently of DPR', () => {
    const bounds = {left: 20, top: 30, width: 1200, height: 600};
    const size = {width: 640, height: 480};
    const point = pointerPosition(620, 330, bounds, 600, 300, 1280, 960, size);
    assert.equal(point.x, 320); assert.equal(point.y, 240); assert.equal(point.inside, true);
    assert.equal(pointerPosition(20, 330, bounds, 600, 300, 1280, 960, size).inside, false);
    const left = pointerPosition(420, 330, bounds, 600, 300, 1280, 960, size);
    const mirrored = pointerPosition(420, 330, bounds, 600, 300, 1280, 960, size, true);
    assert.equal(left.x, 160); assert.equal(mirrored.x, 480);
    assert.equal(pointerPosition(0, 0, {...bounds, width: 0}, 600, 300, 1280, 960, size), null);
});

test('draw, move, independent-axis resize and crossing handles remain bounded', () => {
    const size = {width: 100, height: 80};
    assert.deepEqual(dragRegion('draw', {x: 90, y: 70}, {x: 10, y: 20}, null, size), {x: 10, y: 20, width: 80, height: 50});
    const base = {x: 20, y: 10, width: 30, height: 20};
    assert.deepEqual(dragRegion('move', {x: 30, y: 20}, {x: 200, y: -10}, base, size), {x: 70, y: 0, width: 30, height: 20});
    assert.deepEqual(dragRegion('e', {x: 50, y: 20}, {x: 70, y: 60}, base, size), {...base, width: 50});
    assert.deepEqual(dragRegion('nw', {x: 20, y: 10}, {x: 70, y: 50}, base, size), {x: 50, y: 30, width: 20, height: 20});
    assert.equal(hitRegion({cssX: 50, cssY: 30}, base), 'se');
    assert.equal(hitRegion({cssX: 35, cssY: 20}, {x: 10, y: 0, width: 80, height: 60}), 'move');
});

test('editor requires a current read, preserves dirty draft under reports, and invalidates revisions/source/disconnect', () => {
    const state = new RoiEditorState();
    state.open(target);
    state.observe(models(port), playing, true);
    assert.equal(state.canApply, false);
    const revision = state.revision;
    assert.equal(state.accept({...port, status: 'snapshot'}, revision), true);
    assert.equal(state.canApply, true);
    const draft = {...value, width: .25};
    state.draft = draft; state.dirty = true;
    state.observe(models({...port, value: null}), playing, true);
    assert.equal(state.draft, draft);
    assert.equal(state.reportDiffers, true);
    state.observe(models(port), {...playing, busy: true}, true);
    assert.equal(state.draft, draft, 'other input requests do not discard an edit');
    state.observe(models(port), {...playing, state: 'PAUSED'}, true);
    assert.equal(state.canApply, true);
    assert.deepEqual(state.request('set').expectedSource, {width: 65, height: 47});
    state.draft = null;
    assert.equal(state.request('set').value, null);
    assert.equal(state.request('set').expectedSource, undefined);
    state.observe(models({...port, source: {...source, width: 80}}), playing, true);
    assert.equal(state.draft, undefined);
    assert.equal(state.accept(port, revision), false);
    state.observe(models({...port, configurationId: 2}), playing, true);
    assert.equal(state.known, false);
    state.observe(models(port), null, false);
    assert.equal(state.canRead, false); assert.equal(state.canApply, false);
    state.observe(models(port), playing, true);
    assert.equal(state.canApply, false, 'reconnect cannot replay or restore the draft without readback');
    state.close(); assert.equal(state.target, null); assert.equal(state.draft, undefined);
});

test('READY snapshots can be read without enabling mutation; output identity and basis must match readback', () => {
    const state = new RoiEditorState();
    const stopped = {...port, source: {available: false}, value: null};
    state.open(target); state.observe(models(stopped), {state: 'READY'}, true);
    assert.equal(state.canRead, true);
    assert.equal(state.accept(stopped, state.revision), true);
    assert.equal(state.canApply, false);
    assert.match(state.reason, /Waiting for video/);
    state.observe(models(port), playing, true);
    assert.equal(state.accept({...port, outputIdentity: {producerId: 'other', inferId: 'stage'}}, state.revision), false);
    assert.equal(state.accept({...port, source: {...source, width: 1}}, state.revision), false);
    assert.equal(state.accept(port, state.revision), true);
});

test('pointer source selection uses explicit output identity and validated IREG, never target path or first output', () => {
    const layer = {payloadType: 'InferenceRegion', inferElementId: 'stage', producer: {instanceId: 'infer', component: 'gstreamer/opkinfer'},
        detections: [{type: 'InferenceRegion', data: {spatialValid: true, explicitlyConfigured: true,
            frameId: '7', frameWidth: 65, frameHeight: 47, x: 16, y: 12, width: 33, height: 23}}]};
    const wrong = {...layer, inferElementId: 'other'};
    const index = indexFrame({layers: [wrong, layer]});
    assert.equal(displayedRegion(index, port).region.frameId, '7');
    assert.equal(displayedRegion(index, {...port, source: {...source, width: 64}}), null);
    assert.equal(displayedRegion(null, port), null);
    assert.equal(displayedRegion(indexFrame({layers: [layer, layer]}), port), null);
    assert.equal(displayedRegion(indexFrame({layers: [{...layer, status: 'invalid'}]}), port), null);
});
