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
import {readFile} from 'node:fs/promises';
import {roiErrors, roiPixels, pointerPosition, dragRegion, hitRegion} from '../src/roi-geometry.js';
import {RoiEditorState, displayedRegion, editableRegions} from '../src/roi-editor-state.js';
import {indexFrame} from '../src/overlay-sources.js';
import {PipelineInputClient} from '../src/pipeline-input-client.js';

const target = {elementPath: ['nested', 'infer'], port: 'roi'};
const source = {available: true, width: 65, height: 47};
const value = {x: .25, y: .25, width: .5, height: .5};
const port = {target, supported: true, version: '1.0.0', configurationId: 1, value, source,
    outputIdentity: {producerId: 'infer', inferId: 'stage'}};
const models = capability => [{inputPorts: [capability]}];
const playing = {state: 'PLAYING', pending: '', busy: false};

test('ROI fields validate without clipping and round normalized endpoints like native geometry', () => {
    assert.deepEqual(roiPixels(value, source), {x: 16, y: 12, width: 33, height: 23});
    assert.deepEqual(roiPixels({x: .0015, y: 0, width: .301, height: 1, units: 'normalized'}, {width: 320, height: 320}),
        {x: 0, y: 0, width: 97, height: 320});
    assert.deepEqual(roiPixels(null, source), {x: 0, y: 0, width: 65, height: 47});
    for (const [key, number] of [['x', -1], ['y', NaN], ['width', 0], ['height', Infinity], ['width', 1e-30]])
        assert.ok(roiErrors({...value, [key]: number}, source)[key]);
    assert.ok(roiErrors({...value, x: .9}, source).width);
    assert.ok(roiErrors({x: 0, y: 0, width: 1.5, height: 1, units: 'pixels'}, source).width);
    for (const rect of [{x: 16, y: 12, width: 33, height: 23}, {x: 64, y: 46, width: 1, height: 1}]) {
        assert.deepEqual(roiErrors({...rect, units: 'pixels'}, source), {});
        assert.deepEqual(roiPixels({...rect, units: 'pixels'}, source), rect);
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

test('move, independent-axis resize and crossing handles remain bounded; outside clicks do not draw', () => {
    const size = {width: 100, height: 80};
    const base = {x: 20, y: 10, width: 30, height: 20};
    assert.deepEqual(dragRegion('move', {x: 30, y: 20}, {x: 200, y: -10}, base, size), {x: 70, y: 0, width: 30, height: 20});
    assert.deepEqual(dragRegion('e', {x: 50, y: 20}, {x: 70, y: 60}, base, size), {...base, width: 50});
    assert.deepEqual(dragRegion('nw', {x: 20, y: 10}, {x: 70, y: 50}, base, size), {x: 50, y: 30, width: 20, height: 20});
    assert.equal(hitRegion({cssX: 50, cssY: 30}, base), 'se');
    assert.equal(hitRegion({cssX: 35, cssY: 20}, {x: 10, y: 0, width: 80, height: 60}), 'move');
    assert.equal(hitRegion({cssX: 95, cssY: 75}, base), 'outside');
    assert.equal(hitRegion({cssX: 0, cssY: 0}, null), 'outside');
    for (const rect of [base, {...base, width: 6, height: 6}]) {
        const start = {x: rect.x + rect.width, y: rect.y + rect.height};
        const mode = hitRegion({cssX: start.x, cssY: start.y}, rect);
        assert.equal(mode, 'se');
        assert.deepEqual(dragRegion(mode, start, {x: start.x + 2, y: start.y + 2}, rect, size),
            {...rect, width: rect.width + 2, height: rect.height + 2});
    }
});

test('editor requires a current read, preserves dirty draft under reports, and invalidates revisions/source/disconnect', () => {
    const state = new RoiEditorState();
    state.open(target);
    state.observe(models(port), playing, true);
    assert.equal(state.canCommit, false);
    const revision = state.revision;
    assert.equal(state.accept({...port, status: 'snapshot'}, revision), true);
    assert.equal(state.editable, true);
    assert.equal(state.canCommit, false, 'readback never schedules a write');
    assert.deepEqual(state.pixels, {x: 16, y: 12, width: 33, height: 23});
    const draft = {x: 16, y: 12, width: 20, height: 23, units: 'pixels'};
    state.edit(draft);
    state.observe(models({...port, value: null}), playing, true);
    assert.equal(state.draft, draft);
    assert.equal(state.reportDiffers, true);
    state.observe(models(port), {...playing, busy: true}, true);
    assert.equal(state.draft, draft, 'other input requests do not discard an edit');
    state.observe(models(port), {...playing, state: 'PAUSED'}, true);
    assert.equal(state.canCommit, true);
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
    assert.equal(state.canRead, false); assert.equal(state.canCommit, false);
    state.observe(models(port), playing, true);
    assert.equal(state.canCommit, false, 'reconnect cannot replay or restore the draft without readback');
    state.close(); assert.equal(state.target, null); assert.equal(state.draft, undefined);
});

test('READY snapshots can be read without enabling mutation; output identity and basis must match readback', () => {
    const state = new RoiEditorState();
    const stopped = {...port, source: {available: false}, value: null};
    state.open(target); state.observe(models(stopped), {state: 'READY'}, true);
    assert.equal(state.canRead, true);
    assert.equal(state.accept(stopped, state.revision), true);
    assert.equal(state.canCommit, false);
    assert.match(state.reason, /Waiting for video/);
    state.observe(models(port), playing, true);
    assert.equal(state.accept({...port, outputIdentity: {producerId: 'other', inferId: 'stage'}}, state.revision), false);
    assert.equal(state.accept({...port, source: {...source, width: 1}}, state.revision), false);
    assert.equal(state.accept(port, state.revision), true);
});

test('full-frame readback resolves actual pixels, and an older acknowledgement preserves a newer edit', () => {
    const state = new RoiEditorState();
    state.open(target); state.observe(models(port), playing, true);
    state.accept({...port, value: null}, state.revision);
    assert.deepEqual(state.pixels, {x: 0, y: 0, width: 65, height: 47});
    assert.equal(state.canCommit, false);
    const first = {x: 1, y: 2, width: 30, height: 20, units: 'pixels'};
    state.edit(first);
    const sentEdit = state.editRevision;
    state.pending = true;
    assert.equal(state.editable, true);
    assert.equal(state.canCommit, false);
    const latest = {...first, width: 25};
    state.edit(latest);
    assert.equal(state.accept({...port, value: first}, state.revision, sentEdit), true);
    assert.deepEqual(state.confirmed, first);
    assert.deepEqual(state.draft, latest);
    assert.equal(state.dirty, true);
    state.pending = false;
    state.edit(first); // A cancelled gesture can restore a value acknowledged during that gesture.
    assert.equal(state.dirty, false);
    state.edit(latest);
    assert.deepEqual(state.request('set').value, latest);
    state.accept({...port, value: latest}, state.revision);
    assert.equal(state.canCommit, false);
    state.edit(null);
    assert.equal(state.request('set').value, null);
    assert.deepEqual(state.pixels, {x: 0, y: 0, width: 65, height: 47});
    state.accept({...port, value: null}, state.revision);
    state.edit(first);
    const cropEdit = state.editRevision;
    state.pending = true;
    state.edit(null); // Reset must supersede an in-flight crop even when the last read was full frame.
    assert.equal(state.dirty, true);
    state.accept({...port, value: first}, state.revision, cropEdit);
    state.pending = false;
    assert.equal(state.request('set').value, null);
    state.invalidate();
    assert.equal(state.pixels, null, 'unknown state must not fabricate full-frame parameters');
});

test('pointer source selection uses explicit output identity and validated IREG, never target path or first output', () => {
    const layer = {payloadType: 'InferenceRegion', inferElementId: 'stage', producer: {instanceId: 'infer', component: 'gstreamer/opkinfer'},
        detections: [{type: 'InferenceRegion', data: {spatialValid: true, explicitlyConfigured: true,
            frameId: '7', frameWidth: 65, frameHeight: 47, x: 16, y: 12, width: 33, height: 23}}]};
    const wrong = {...layer, inferElementId: 'other'};
    const index = indexFrame({layers: [wrong, layer]});
    assert.equal(displayedRegion(index, port).frameId, '7');
    assert.equal(displayedRegion(index, {...port, source: {...source, width: 64}}), null);
    assert.equal(displayedRegion(null, port), null);
    assert.equal(displayedRegion(indexFrame({layers: [layer, layer]}), port), null);
    assert.equal(displayedRegion(indexFrame({layers: [{...layer, status: 'invalid'}]}), port), null);
    const other = {...port, target: {port: 'roi', elementPath: ['nested', 'other']},
        outputIdentity: {...port.outputIdentity, inferId: 'other'}};
    const inventory = [{inputPorts: [port, other]}];
    assert.equal(editableRegions(index, inventory, playing, true).length, 2);
    assert.deepEqual(editableRegions(index, inventory, playing, false), []);
    assert.deepEqual(editableRegions(index, inventory, {state: 'READY'}, true), []);
    assert.deepEqual(editableRegions(null, inventory, playing, true), []);
    assert.deepEqual(editableRegions(index, [{inputPorts: [port, {...other, target: port.target}]}], playing, true), []);
    assert.deepEqual(editableRegions(index, [{inputPorts: [port, {...other, outputIdentity: port.outputIdentity}]}], playing, true), []);
    assert.equal(editableRegions(index, [{inputPorts: [port, {...other, source: {...source, width: 1}}]}], playing, true).length, 1);
});

// The same minimal DOM/event doubles as client-osd.test.mjs, with real input-client promises.
// Only socket ownership and the displayed-frame getter are isolated from the editor module.
class Element {
    constructor() {
        this.listeners = new Map();
        this.style = {setProperty(name, value) { this[name] = value; }};
        this.children = [];
        this.classList = {contains: () => false};
        this.isConnected = true;
        this.captures = new Set();
        this.hiddenWrites = 0;
    }
    get hidden() { return this._hidden; }
    set hidden(value) { this.hiddenWrites++; this._hidden = value; }
    get value() { return this._value || ''; }
    set value(value) { this._value = String(value); }
    get valueAsNumber() { return this.value === '' ? NaN : Number(this.value); }
    addEventListener(type, listener) { this.listeners.set(type, listener); }
    fire(type, event = {}) { this.listeners.get(type)?.({preventDefault() {}, ...event}); }
    dispatchEvent(event) { this.fire(event.type, event); }
    setAttribute(name, value) { this[name] = value; }
    setCustomValidity(value) { this.validityMessage = value; }
    append(...nodes) { for (const node of nodes) { node.parentElement = this; this.children.push(node); } }
    replaceChildren(...nodes) { this.children = []; this.append(...nodes); }
    querySelector(tag) { return tag === 'summary' ? this.summary : this.querySelectorAll(tag)[0]; }
    querySelectorAll(tag) { return this.children.filter(node => node.tag === tag); }
    contains(node) { return this === node || this.children.some(child => child.contains(node)); }
    matches() { return Boolean(this.popoverOpen); }
    showPopover() { this.popoverOpen = true; queueMicrotask(() => this.fire('toggle', {newState: 'open'})); }
    hidePopover() { this.popoverOpen = false; queueMicrotask(() => this.fire('toggle', {newState: 'closed'})); }
    focus() {}
    getBoundingClientRect() { return this.bounds || {left: 0, top: 0, width: 65, height: 47}; }
    hasPointerCapture(id) { return this.captures.has(id); }
    setPointerCapture(id) { this.captures.add(id); }
    releasePointerCapture(id) { this.captures.delete(id); this.fire('lostpointercapture', {pointerId: id}); }
}

let editorImports = 0;
async function editorHarness(t) {
    const originals = Object.fromEntries(['window', 'document', 'getComputedStyle'].map(name => [name, Object.getOwnPropertyDescriptor(globalThis, name)]));
    const html = await readFile(new URL('../content/index.html', import.meta.url), 'utf8');
    const elements = new Map([...html.matchAll(/\bid="([^"]+)"/g)].map(([, id]) => [id, Object.assign(new Element(), {id})]));
    const get = id => elements.get(id);
    const window = new Element(), document = new Element();
    const frames = new Map(), requests = [], hosts = new Map();
    let frameId = 0, displayed = null, edited = null;
    const client = new PipelineInputClient({setTimer: () => 0, clearTimer() {}});
    const connect = () => { client.bind({readyState: 1, send: wire => requests.push(JSON.parse(wire))}); client.supported = true; };
    connect();
    const ports = [structuredClone(port)];
    const hostFor = capability => {
        const key = JSON.stringify(capability.target.elementPath);
        if (!hosts.has(key)) {
            const host = new Element();
            host.summary = new Element();
            host.summary.dataset = {roiTarget: key};
            host.summary.parentElement = host;
            hosts.set(key, host);
        }
        return hosts.get(key);
    };
    window.requestAnimationFrame = callback => { frames.set(++frameId, callback); return frameId; };
    window.cancelAnimationFrame = id => frames.delete(id);
    window.roiTest = {requestPipelineInput: (...args) => client.request(...args), roiInputsAvailable: () => client.available(),
        getDisplayedFrameIndex: () => displayed, setInferenceRegionEditing: identity => { edited = identity; }};
    document.getElementById = get;
    document.createElement = tag => Object.assign(new Element(), {tag});
    document.body = new Element();
    document.querySelector = () => null;
    document.querySelectorAll = () => ports.map(capability => hostFor(capability).summary);
    const context = {setTransform() {}, clearRect() {}, save() {}, restore() {}, beginPath() {}, rect() {}, clip() {},
        strokeRect() {}, fillRect() {}, fillText() {}, measureText: () => ({width: 30})};
    for (const id of ['roiEditCanvas', 'clientOsdCanvas', 'video']) Object.assign(get(id), {clientWidth: 65, clientHeight: 47, getContext: () => context});
    Object.assign(get('video'), {videoWidth: 65, videoHeight: 47, readyState: 2});
    get('roiEditEnabled').checked = false;
    Object.assign(globalThis, {window, document, getComputedStyle: () => ({display: 'block', visibility: 'visible', opacity: '1',
        transform: 'none', objectFit: 'contain', objectPosition: '50% 50%', paddingLeft: '4px'})});
    const flush = () => new Promise(resolve => setImmediate(resolve));
    t.after(async () => {
        client.disconnect(client.socket);
        await flush();
        for (const [name, descriptor] of Object.entries(originals)) {
            if (descriptor) Object.defineProperty(globalThis, name, descriptor);
            else delete globalThis[name];
        }
    });
    const code = (await readFile(new URL('../src/roi-editor.js', import.meta.url), 'utf8'))
        .replace("import {requestPipelineInput, roiInputsAvailable} from './ctrlws.js';",
            'const {requestPipelineInput, roiInputsAvailable} = window.roiTest;')
        .replace("import {getDisplayedFrameIndex, setInferenceRegionEditing} from './client-osd.js';",
            'const {getDisplayedFrameIndex, setInferenceRegionEditing} = window.roiTest;')
        .replace(/from '(\.\/[^']+)'/g, (_, path) => `from '${new URL(path, new URL('../src/', import.meta.url)).href}'`);
    await import(`data:text/javascript;base64,${Buffer.from(`${code}\n//# sourceURL=roi-editor-harness-${++editorImports}.js`).toString('base64')}`);
    const report = () => {
        window.fire('pipeline-state-change', {detail: playing});
        window.fire('models-change', {detail: structuredClone(ports.map(capability => ({inputPorts: [capability]})))});
    };
    const match = (available = true) => {
        displayed = available ? indexFrame({layers: (Array.isArray(available) ? available : ports).map(capability => ({payloadType: 'InferenceRegion',
            inferElementId: capability.outputIdentity.inferId, producer: {instanceId: capability.outputIdentity.producerId, component: 'gstreamer/opkinfer'},
            detections: [{type: 'InferenceRegion', data: {...roiPixels(capability.value, capability.source), spatialValid: true,
                explicitlyConfigured: capability.value !== null, frameId: '7', frameWidth: capability.source.width, frameHeight: capability.source.height}}]}))}) : null;
    };
    const open = (capability = ports[0]) => {
        const host = hostFor(capability);
        host.open = true;
        window.fire('roi-editor-toggle', {detail: {host, target: capability.target, label: capability.outputIdentity.inferId}});
    };
    const reply = async (request = requests.at(-1), capability = ports.find(item => JSON.stringify(item.target) === JSON.stringify(request.target))) => {
        client.receive({type: 'pipeline_input_result', version: '1.0.0', requestId: request.requestId, operation: request.operation,
            target: request.target, configurationId: request.configurationId, status: request.operation === 'get' ? 'snapshot' : 'accepted',
            value: capability.value, source: capability.source, outputIdentity: capability.outputIdentity}, client.socket);
        await flush();
    };
    const enable = checked => { get('roiEditEnabled').checked = checked; get('roiEditEnabled').fire('change'); };
    const input = (key, value) => { get(`roi${key}`).value = value; get(`roi${key}`).fire('input'); };
    const pointer = (type, x = 32, y = 23, pointerId = 1) => get('roiEditCanvas').fire(type, {button: 0, pointerId, clientX: x, clientY: y});
    report(); match();
    return {get, window, document, ports, requests, client, connect, report, match, open, reply, enable, input, pointer, flush, frames,
        get edited() { return edited; },
        tick() { for (const [id, callback] of [...frames]) { frames.delete(id); callback(); } },
        async ready() { enable(true); open(); await reply(); }};
}

test('pointer release rechecks the displayed match before any RAF; numeric commits do not require a match', async t => {
    const env = await editorHarness(t);
    await env.ready();
    env.pointer('pointerdown'); env.pointer('pointermove', 34, 25);
    assert.equal(env.get('roiX').value, '18');
    env.match(false); // Lost after the last move, without an intervening drawEditor callback.
    env.pointer('pointerup', 34, 25);
    assert.equal(env.get('roiX').value, '16');
    assert.equal(env.requests.filter(request => request.operation === 'set').length, 0);
    env.input('X', 18); env.get('roiX').fire('change');
    assert.equal(env.requests.at(-1).operation, 'set');
    assert.equal(env.requests.at(-1).value.x, 18);
});

for (const startup of [
    {x: 319, y: 319, width: 1, height: 1, units: 'pixels'},
    {x: 250, y: 250, width: 60, height: 60, units: 'pixels'},
    {x: .0015, y: .2, width: .301, height: .6, units: 'normalized'},
]) test(`startup ${JSON.stringify(startup)} stays read-only until explicit reset and fixed pixel edits`, async t => {
    const env = await editorHarness(t);
    const capability = env.ports[0];
    capability.source = {available: true, width: 320, height: 320};
    capability.value = startup;
    env.report(); env.match(); await env.ready();
    const pixels = roiPixels(startup, capability.source);
    for (const key of ['x', 'y', 'width', 'height']) assert.equal(env.get(`roi${key[0].toUpperCase()}${key.slice(1)}`).value, String(pixels[key]));
    env.input('X', capability.source.width); env.get('roiX').fire('change');
    assert.match(env.get('roiXError').textContent, /Coordinate must be inside/);
    env.document.fire('keydown', {key: 'Escape'}); env.open(); await env.reply();
    assert.equal(env.requests.filter(request => request.operation === 'set').length, 0);
    assert.equal(env.get('roiX').value, String(pixels.x));
    env.get('roiReset').fire('click');
    assert.equal(env.requests.at(-1).value, null);
    assert.equal(env.requests.at(-1).expectedSource, undefined);
    capability.value = null; await env.reply();
    for (const [field, value] of [['Width', 128], ['Height', 96], ['X', 32], ['Y', 16]]) {
        env.input(field, value); env.get(`roi${field}`).fire('change');
        const write = env.requests.at(-1);
        assert.equal(write.operation, 'set');
        assert.equal(write.value[field.toLowerCase()], value);
        assert.deepEqual(write.expectedSource, {width: 320, height: 320});
        capability.value = write.value; await env.reply();
    }
    assert.deepEqual(capability.value, {x: 32, y: 16, width: 128, height: 96, units: 'pixels'});
});

test('external reports deferred by a draft are read when the draft becomes clean or its gesture is cancelled', async t => {
    const env = await editorHarness(t);
    await env.ready();
    env.input('Width', 20);
    env.ports[0].value = {x: 1, y: 2, width: 30, height: 20, units: 'pixels'};
    env.report();
    assert.match(env.get('roiReportNotice').textContent, /another client/);
    assert.equal(env.requests.length, 1);
    env.input('Width', 33);
    assert.equal(env.requests.at(-1).operation, 'get');
    assert.equal(env.requests.length, 2);
    await env.reply();
    assert.equal(env.get('roiX').value, '1');
    assert.equal(env.get('roiWidth').value, '30');
    env.pointer('pointerdown', 16, 12); env.pointer('pointermove', 18, 14);
    env.ports[0].value = null; env.report();
    assert.equal(env.requests.length, 2);
    env.pointer('pointercancel');
    await env.flush();
    assert.equal(env.requests.length, 3);
    assert.equal(env.requests.at(-1).operation, 'get');
    await env.reply();
    assert.equal(env.get('roiWidth').value, '65');
    assert.equal(env.get('roiReportNotice').textContent, '');
});

for (const finish of ['Escape', 'outside click', 'native dismissal', 'select current', 'select other', 'cancel pointer', 'stale release', 'stale selection']) {
    test(`deferred read resumes after overlap ${finish}, without accepting stale choices`, async t => {
        const env = await editorHarness(t);
        await env.ready();
        const other = {...structuredClone(env.ports[0]), target: {port: 'roi', elementPath: ['other']},
            outputIdentity: {producerId: 'other', inferId: 'other'}};
        env.ports.push(other); env.report(); env.match();
        env.pointer('pointerdown'); // Overlap is pending, not yet a menu or a drag.
        env.ports[0].value = {x: 16, y: 12, width: 30, height: 23, units: 'pixels'};
        env.report(); await env.flush();
        assert.equal(env.requests.length, 1, 'the unfinished pointer interaction defers the external read');
        const picker = env.get('roiPicker');
        if (finish === 'cancel pointer') env.pointer('pointercancel');
        else {
            if (finish === 'stale release') env.match(false);
            env.pointer('pointerup');
            if (finish !== 'stale release') {
                await env.flush();
                assert.equal(picker.matches(':popover-open'), true);
                assert.equal(env.requests.length, 1, 'the open menu defers the read until selection or dismissal');
                if (finish === 'Escape') env.document.fire('keydown', {key: 'Escape'});
                else if (finish === 'outside click') env.document.fire('pointerdown', {target: env.get('roiSource')});
                else if (finish === 'native dismissal') picker.hidePopover();
                else {
                    if (finish === 'stale selection') env.match(false);
                    picker.children[finish === 'select current' ? 0 : 1].fire('click');
                }
            }
        }
        await env.flush();
        assert.equal(picker.matches(':popover-open'), false);
        assert.equal(env.requests.length, 2);
        const read = env.requests.at(-1);
        assert.equal(read.operation, 'get');
        assert.deepEqual(read.target, finish === 'select other' ? other.target : port.target);
        await env.reply();
        assert.equal(env.get('roiWidth').value, finish === 'select other' ? '33' : '30');
        assert.equal(env.requests.filter(request => request.operation === 'set').length, 0);
    });
}

test('release cancels a missing selected region even with another match, and rejects changed layout/configuration', async t => {
    const env = await editorHarness(t);
    await env.ready();
    const other = {...structuredClone(env.ports[0]), target: {port: 'roi', elementPath: ['other']},
        outputIdentity: {producerId: 'other', inferId: 'other'}};
    env.ports.push(other); env.report();
    env.pointer('pointerdown'); env.pointer('pointermove', 34, 25);
    env.match([other]);
    env.pointer('pointerup', 34, 25);
    assert.equal(env.get('roiX').value, '16');
    env.match([env.ports[0]]);
    env.pointer('pointerdown'); env.pointer('pointermove', 34, 25);
    for (const id of ['roiEditCanvas', 'clientOsdCanvas', 'video']) env.get(id).bounds = {left: 2, top: 0, width: 65, height: 47};
    env.pointer('pointerup', 34, 25);
    assert.equal(env.get('roiX').value, '16');
    env.pointer('pointerdown', 34, 23); env.pointer('pointermove', 36, 25);
    env.ports[0].configurationId++; env.report();
    env.pointer('pointerup', 36, 25);
    assert.equal(env.get('roiEditCanvas').hasPointerCapture(1), false);
    assert.equal(env.requests.at(-1).operation, 'get');
    assert.equal(env.requests.filter(request => request.operation === 'set').length, 0);
    await env.reply();
    assert.equal(env.get('roiX').value, '16');
});

test('unrelated cancellation and capture loss preserve active and readback-pending pointer gestures', async t => {
    const env = await editorHarness(t);
    await env.ready();
    env.pointer('pointerdown'); env.pointer('pointermove', 34, 25);
    for (const type of ['pointercancel', 'lostpointercapture']) env.pointer(type, 34, 25, 2);
    assert.equal(env.get('roiEditCanvas').hasPointerCapture(1), true);
    assert.equal(env.get('roiX').value, '18');
    env.pointer('pointerup', 34, 25);
    assert.equal(env.requests.at(-1).operation, 'set');
    env.ports[0].value = env.requests.at(-1).value; await env.reply();
    env.window.fire('pipeline-stopped'); // Require a new read on the next selection.
    env.pointer('pointerdown');
    assert.equal(env.requests.at(-1).operation, 'get');
    for (const type of ['pointercancel', 'lostpointercapture']) env.pointer(type, 34, 25, 2);
    env.pointer('pointermove', 34, 25);
    await env.reply();
    assert.equal(env.get('roiX').value, '20');
    env.pointer('pointercancel');
    assert.equal(env.get('roiEditCanvas').hasPointerCapture(1), false);
    assert.equal(env.get('roiX').value, '18');
    assert.equal(env.requests.filter(request => request.operation === 'set').length, 1);
});

for (const notificationFirst of [true, false]) test(`disconnect uncertainty survives ${notificationFirst ? 'state notification' : 'promise rejection'} first, until same-target/config GET`, async t => {
    const env = await editorHarness(t);
    await env.ready();
    env.input('Width', 20); env.get('roiWidth').fire('change');
    assert.equal(env.requests.at(-1).operation, 'set');
    const oldWrite = env.requests.at(-1);
    env.client.disconnect(env.client.socket);
    if (!notificationFirst) await env.flush();
    env.window.fire('pipeline-state-change', {detail: null});
    await env.flush();
    assert.match(env.get('roiError').textContent, /Outcome unknown/);
    env.connect(); env.report();
    assert.equal(env.requests.at(-1).operation, 'get');
    assert.match(env.get('roiError').textContent, /Outcome unknown/);
    // A failed refresh does not claim the write's outcome is known.
    const failedRead = env.requests.at(-1);
    env.client.receive({type: 'pipeline_input_result', version: '1.0.0', requestId: failedRead.requestId,
        operation: 'get', configurationId: failedRead.configurationId, target: failedRead.target,
        status: 'rejected', error: {code: 'busy', message: 'Try again'}}, env.client.socket);
    await env.flush();
    assert.match(env.get('roiError').textContent, /Outcome unknown/);
    const other = {...structuredClone(env.ports[0]), target: {port: 'roi', elementPath: ['other']},
        outputIdentity: {producerId: 'other', inferId: 'other'}};
    env.ports.push(other); env.report(); env.open(other); await env.reply();
    assert.equal(env.get('roiError').hidden, true, 'another stage never inherits the readback warning');
    env.open();
    assert.match(env.get('roiError').textContent, /Outcome unknown/);
    env.ports[0].value = oldWrite.value; await env.reply();
    assert.equal(env.get('roiError').hidden, true);
    assert.equal(env.get('roiWidth').value, '20');
    assert.equal(env.requests.filter(request => request.operation === 'set').length, 1, 'reconnect and GET never replay a write');
});

test('multi-stage lost acknowledgements are scoped, and connected inventories retire obsolete configurations even off-stage', async t => {
    const env = await editorHarness(t);
    const other = {...structuredClone(env.ports[0]), target: {port: 'roi', elementPath: ['other']},
        outputIdentity: {producerId: 'other', inferId: 'other'}};
    env.ports.push(other); env.report();
    await env.ready();
    env.input('Width', 20); env.get('roiWidth').fire('change');
    const firstWrite = env.requests.at(-1);
    env.open(other); await env.reply(); // Retires tracking, not the first stage's uncertain outcome.
    assert.equal(env.get('roiError').hidden, true);
    env.input('Width', 21); env.get('roiWidth').fire('change');
    env.client.disconnect(env.client.socket);
    env.window.fire('pipeline-state-change', {detail: null}); await env.flush();
    assert.match(env.get('roiError').textContent, /Outcome unknown for \["other"\]/);
    assert.doesNotMatch(env.get('roiError').textContent, /nested/);
    env.connect(); env.report(); await env.reply();
    assert.equal(env.get('roiError').hidden, true);
    env.open();
    assert.match(env.get('roiError').textContent, /Outcome unknown for \["nested","infer"\]/);
    // Disconnect while that GET is pending must not retire its warning either.
    env.client.disconnect(env.client.socket);
    env.window.fire('pipeline-state-change', {detail: null}); await env.flush();
    assert.match(env.get('roiError').textContent, /Outcome unknown/);
    env.connect(); env.report(); env.open(other); await env.reply();
    env.ports[0].configurationId = 2; env.report(); // Authoritative change while a different stage is selected.
    env.open();
    assert.equal(env.get('roiError').hidden, true, 'obsolete configuration needs no impossible readback');
    // Reusing the old fixture ID exposes whether the warning was deleted rather than merely hidden.
    env.ports[0].configurationId = 1; env.report();
    assert.equal(env.get('roiError').hidden, true);
    await env.reply(firstWrite); // A late SET result cannot revive its retired warning or replace the GET.
    assert.equal(env.get('roiWidth').value, '');
    await env.reply();
    assert.equal(env.get('roiError').hidden, true);
    assert.equal(env.requests.filter(request => request.operation === 'set').length, 2);
});

test('editor animation is dormant when disabled and restores read-only outlines when disabled mid-gesture', async t => {
    const env = await editorHarness(t);
    const canvas = env.get('roiEditCanvas');
    assert.equal(env.frames.size, 0);
    assert.equal(canvas.hidden, true);
    const writes = canvas.hiddenWrites;
    env.tick(); env.report();
    assert.equal(canvas.hiddenWrites, writes);
    await env.ready(); env.tick();
    assert.equal(env.frames.size, 1);
    assert.equal(canvas.hidden, false);
    assert.deepEqual(env.edited, port.outputIdentity);
    const enabledWrites = canvas.hiddenWrites;
    env.tick(); env.tick();
    assert.equal(canvas.hiddenWrites, enabledWrites, 'do not rewrite hidden on each frame');
    env.pointer('pointerdown'); env.pointer('pointermove', 34, 25);
    env.enable(false);
    assert.equal(env.frames.size, 0);
    assert.equal(canvas.hidden, true);
    assert.equal(canvas.hasPointerCapture(1), false);
    assert.equal(env.edited, null, 'the normal OSD must no longer suppress the selected producer');
    env.pointer('pointerup', 34, 25);
    assert.equal(env.requests.filter(request => request.operation === 'set').length, 0);
    await env.reply();
    assert.equal(env.get('roiX').value, '16');
    env.enable(true); await env.reply(); env.tick();
    assert.equal(env.frames.size, 1, 'reenabling starts exactly one drawing loop');
    env.window.fire('pipeline-stopped'); env.match(false); env.tick();
    assert.equal(canvas.style.visibility, 'hidden');
    assert.equal(env.edited, null);
});
