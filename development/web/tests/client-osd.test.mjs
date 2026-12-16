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
import {readFile} from 'node:fs/promises';
import test from 'node:test';
import {OVERLAY_STORAGE_KEY} from '../src/overlays.js';
import {outputSource, sourceKey} from '../src/overlay-sources.js';
import {OVERLAY_FEATURES} from '../src/overlay-features.js';
import {fixtureFeatures} from './overlay-test-utils.mjs';
import semanticSegmentation from '../src/features/semantic-segmentation.js';
import {roiColor} from '../src/roi-presentation.js';

// Minimal DOM double, following video-layout.test.mjs. Native focus and form
// validation are also exercised in the browser; this checks editor transitions.
class Element {
    constructor(tag) {
        this.tag = tag;
        this.children = [];
        this.listeners = new Map();
        this.selectedIndex = -1;
        this.hidden = false;
        this.isConnected = true;
        this.style = {setProperty(name, value) { this[name] = value; }};
    }
    addEventListener(type, listener) { this.listeners.set(type, listener); }
    fire(type, event = {}) { this.listeners.get(type)?.({preventDefault() {}, ...event}); }
    setAttribute(name, value) { this[name] = value; }
    append(...children) { this.children.push(...children); }
    removeChild(child) { this.children.splice(this.children.indexOf(child), 1); }
    insertBefore(child, next) { this.children.splice(next ? this.children.indexOf(next) : this.children.length, 0, child); }
    replaceChildren(...children) { this.children = children; this.selectedIndex = -1; }
    get options() { return this.children; }
    add(option) { this.append(option); if (this.selectedIndex < 0) this.selectedIndex = 0; }
    get value() { return this.tag === 'select' ? this.options[this.selectedIndex]?.value || '' : this._value || ''; }
    set value(value) {
        if (this.tag === 'select') this.selectedIndex = this.options.findIndex((option) => option.value === value);
        else this._value = String(value);
    }
    get textContent() { return this._text || this.children.map((child) => child.textContent).join(''); }
    set textContent(text) { this._text = String(text); this.children = []; }
    focus() { document.activeElement = this; }
    showModal() { this.open = true; }
    close() { this.open = false; this.fire('close'); }
}

function find(element, predicate) {
    if (predicate(element)) return element;
    for (const child of element.children) {
        const result = find(child, predicate);
        if (result) return result;
    }
}

test('single-source UI, live discovery, saved editing and cancel/apply retain source identity and styles', async () => {
    // UI tests use non-drawing plugins, so the foundation is testable before
    // any production rendering feature is registered.
    const registered = [...OVERLAY_FEATURES];
    OVERLAY_FEATURES.splice(0, OVERLAY_FEATURES.length, ...fixtureFeatures());
    const originals = Object.fromEntries(['document', 'window', 'Option', 'performance']
        .map((name) => [name, Object.getOwnPropertyDescriptor(globalThis, name)]));
    const html = await readFile(new URL('../content/index.html', import.meta.url), 'utf8');
    const elements = new Map([...html.matchAll(/<(\w+)\b[^>]*\bid="([^"]+)"[^>]*>/g)]
        .map(([markup, tag, id]) => {
            const element = new Element(tag);
            element.hidden = /\bhidden\b/.test(markup);
            return [id, element];
        }));
    const get = (id) => elements.get(id);
    const storage = new Map([[OVERLAY_STORAGE_KEY, JSON.stringify({version: 3, overlays: []})]]);
    let storageWrites = 0;
    const window = new Element('window');
    window.localStorage = {getItem: (key) => storage.get(key) ?? null,
        setItem: (key, value) => { storageWrites++; storage.set(key, value); }};
    let animationFrame;
    window.requestAnimationFrame = (callback) => { animationFrame = callback; };
    let clears = 0;
    const context = {setTransform() {}, clearRect() { clears++; }, save() {}, restore() {}};
    Object.assign(get('clientOsdCanvas'), {width: 640, height: 480, clientWidth: 640, clientHeight: 480, getContext: () => context});
    Object.assign(get('video'), {videoWidth: 640, videoHeight: 480, requestVideoFrameCallback() {}});
    globalThis.window = window;
    let now = 1000;
    globalThis.performance = {now: () => now};
    globalThis.document = Object.assign(new Element('document'), {getElementById: get, createElement: (tag) => new Element(tag)});
    globalThis.Option = class extends Element {
        constructor(text, value) { super('option'); this.textContent = text; this.value = value; }
    };
    try {
        await import('../src/client-osd.js');
        const panel = get('clientOsdControlsPanel');
        const panelToggle = get('clientOsdControlsBtn');
        assert.equal(panel.hidden, true);
        panelToggle.fire('click');
        assert.equal(panel.hidden, false);
        assert.equal(panelToggle['aria-expanded'], 'true');
        document.fire('click', {target: get('models-container'), composedPath: () => [get('models-container'), document]});
        document.fire('keydown', {key: 'Escape'});
        assert.equal(panel.hidden, false);
        panelToggle.fire('click');
        assert.equal(panel.hidden, true);
        assert.equal(panelToggle['aria-pressed'], 'false');
        panelToggle.fire('click');
        const first = {payloadType: 'BoxDetections', model: 'YOLO26n', engine: 'ONNX', count: 0, detections: []};
        const second = {...first, engine: 'MNN'};
        const firstKey = sourceKey(outputSource(first));
        const secondKey = sourceKey(outputSource(second));
        const emit = (layers) => window.fire('metadata-message', {detail: {frame_results: {layers}}});
        const styleInput = (type) => find(get('overlayEditorSettings'), (element) => element.tag === 'input' && element.type === type);
        const setStyle = (type, value) => { const input = styleInput(type); input.value = value; input.fire('input'); };
        const saved = () => JSON.parse(storage.get(OVERLAY_STORAGE_KEY)).overlays;
        const cardButton = (text) => find(get('overlayList'), (element) => element.tag === 'button' && element.textContent === text);

        get('addOverlayBtn').fire('click');
        assert.equal(get('saveOverlayBtn').disabled, false);
        assert.ok(get('overlayFeature').options.some((option) => option.value === 'gaze'));
        emit([first, {...first}]);
        assert.equal(panel.hidden, false);
        assert.equal(get('overlayFeature').options[0].textContent, 'Bounding boxes');
        assert.equal(get('overlayOutput').value, firstKey);
        assert.equal(get('overlayOutput').options.length, 1);
        assert.equal(get('overlaySourceField').hidden, true);
        assert.equal(get('overlayOutput').disabled, true);
        assert.equal(get('overlayOutput').required, false);
        assert.equal(get('overlaySourceSummary').textContent, 'From YOLO26n');
        assert.equal(get('overlaySourceDetails').open, false);
        assert.ok(get('overlaySourceDetails').textContent.includes('BoxDetections'));
        assert.equal(get('saveOverlayBtn').disabled, false);
        setStyle('color', '#123456');
        setStyle('range', '0.42');
        const color = styleInput('color');

        emit([second, first]);
        assert.equal(get('overlaySourceField').hidden, false);
        assert.equal(get('overlaySourceSummary').hidden, true);
        assert.equal(get('overlayOutput').disabled, false);
        assert.equal(get('overlayOutput').required, true);
        assert.equal(get('overlayOutput').value, firstKey);
        assert.equal(styleInput('color'), color);
        assert.equal(styleInput('range').value, '0.42');
        assert.deepEqual(get('overlayOutput').options.map((option) => option.textContent), ['YOLO26n (ONNX)', 'YOLO26n (MNN)']);
        get('overlayForm').fire('submit');
        assert.deepEqual(saved(), [{featureId: 'bounding-boxes', selection: {primary: outputSource(first)},
            enabled: true, settings: {color: '#123456', opacity: 0.42}}]);
        assert.ok(get('overlayList').textContent.includes('Bounding boxes · YOLO26n (ONNX)'));
        const firstCard = get('overlayList').children[0];
        const disclosure = find(firstCard, (element) => element.className === 'overlay-toggle');
        const settings = find(firstCard, (element) => element.className === 'overlay-settings');
        assert.equal(settings.hidden, true);
        assert.equal(disclosure['aria-expanded'], 'false');
        assert.equal(firstCard.style['--overlay-color'], '#123456');
        assert.equal(firstCard['data-unavailable'], 'false');
        assert.ok(find(firstCard, (element) => element.className === 'overlay-swatch'));
        disclosure.fire('click');
        assert.equal(settings.hidden, false);
        assert.equal(disclosure['aria-expanded'], 'true');
        const rowColor = find(settings, (element) => element.tag === 'input' && element.type === 'color');
        const beforeColor = storageWrites;
        rowColor.value = '#ffffff';
        rowColor.fire('input');
        assert.equal(firstCard.style['--overlay-color'], '#ffffff');
        assert.equal(storageWrites, beforeColor);
        assert.equal(saved()[0].settings.color, '#123456');
        rowColor.fire('change');
        assert.equal(storageWrites, beforeColor + 1);
        assert.equal(saved()[0].settings.color, '#ffffff');
        rowColor.value = '#123456';
        rowColor.fire('input');
        rowColor.fire('change');
        const rowOpacity = find(settings, (element) => element.tag === 'input' && element.type === 'range');
        const beforeDrag = storageWrites;
        for (let i = 1; i <= 60; i++) {
            rowOpacity.value = String(i / 100);
            rowOpacity.fire('input');
        }
        assert.equal(storageWrites, beforeDrag);
        assert.equal(saved()[0].settings.opacity, 0.42);
        rowOpacity.fire('change');
        assert.equal(storageWrites, beforeDrag + 1);
        assert.equal(saved()[0].settings.opacity, 0.6);
        rowOpacity.value = '0.42';
        rowOpacity.fire('input');
        rowOpacity.fire('change');

        // A second saved overlay makes ordering and edits of the first observable.
        get('addOverlayBtn').fire('click');
        get('overlayOutput').value = secondKey;
        get('overlayOutput').fire('change');
        get('overlayForm').fire('submit');
        assert.equal(get('overlayList').children[0], firstCard, 'adding an overlay preserves existing controls');
        const checkbox = find(get('overlayList'), (element) => element.tag === 'input' && element.type === 'checkbox');
        assert.equal(checkbox.role, 'switch');
        assert.ok(find(get('overlayList'), (element) => element.className === 'model-toggle-track'));
        checkbox.checked = false;
        checkbox.fire('change');
        assert.equal(find(get('overlayList').children[0], (element) => element.className === 'overlay-settings').hidden, false);
        assert.equal(get('overlayList').children[0].style['--overlay-color'], '#123456');
        const beforeEdit = storage.get(OVERLAY_STORAGE_KEY);
        const secondCard = get('overlayList').children[1];
        window.fire('metadata-connection', {detail: {connected: false}});
        assert.equal(get('overlayList').children[0].style['--overlay-color'], '#123456');
        assert.equal(get('overlayList').children[0]['data-unavailable'], 'true');
        cardButton('Change source…').fire('click');
        assert.equal(get('overlayOutput').value, firstKey);
        assert.equal(get('overlaySourceField').hidden, true);
        assert.equal(styleInput('color').value, '#123456');
        assert.equal(get('overlayEditorHint').textContent, 'Waiting for source');
        setStyle('range', '0.15');
        emit([second]);
        assert.equal(get('overlaySourceField').hidden, false);
        assert.equal(get('overlayOutput').value, firstKey);
        assert.equal(styleInput('range').value, '0.15');
        window.fire('metadata-connection', {detail: {connected: false}});
        assert.equal(get('overlaySourceField').hidden, true);
        assert.equal(styleInput('range').value, '0.15');
        emit([first, second]);
        assert.equal(get('overlayList').children[0].style['--overlay-color'], '#123456');
        get('cancelOverlayBtn').fire('click');
        assert.equal(storage.get(OVERLAY_STORAGE_KEY), beforeEdit);

        cardButton('Change source…').fire('click');
        assert.equal(styleInput('range').value, '0.42');
        setStyle('range', '0.6');
        get('overlayForm').fire('submit');
        assert.deepEqual(saved().map((overlay) => sourceKey(overlay.selection.primary)), [firstKey, secondKey]);
        assert.equal(saved()[0].enabled, false);
        assert.deepEqual(saved()[0].settings, {color: '#123456', opacity: 0.6});
        assert.equal(get('overlayList').children[1], secondCard, 'editing replaces only the edited card and preserves order');

        const unsupported = {payloadType: 'TestUnsupportedPayload', model: 'Unsupported fixture', count: 0, detections: []};
        emit([first, unsupported]);
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = 'test-unsupported';
        get('overlayFeature').fire('change');
        assert.equal(get('overlaySourceField').hidden, true);
        assert.equal(get('saveOverlayBtn').disabled, true);
        assert.match(get('overlayEditorHint').textContent, /not supported/);
        get('cancelOverlayBtn').fire('click');
        assert.equal(saved().length, 2);

        const tracked = {...first, payloadType: 'ObjectTracks',
            producer: {instanceId: 'tracker/0', component: 'tracker'},
            detections: [{type: 'Rect', data: {identity: {trackerId: 'tracker', sessionId: 'session', trackId: '7'}}}]};
        emit([first, tracked]);
        get('addOverlayBtn').fire('click');
        assert.ok(get('overlayFeature').options.some((option) => option.textContent === 'Tracked objects'));
        get('overlayFeature').value = 'tracked-objects';
        get('overlayFeature').fire('change');
        assert.match(get('overlayEditorHint').textContent, /trail history/);
        const trailsControl = find(get('overlayEditorSettings'), (element) => element.tag === 'label' && element.textContent === 'Trails');
        const trailsInput = find(trailsControl, (element) => element.tag === 'input');
        assert.equal(trailsInput.checked, true);
        trailsInput.checked = false;
        trailsInput.fire('change');
        assert.equal(get('overlayEditorHint').textContent, '');
        get('overlayForm').fire('submit');
        assert.equal(saved()[2].featureId, 'tracked-objects');
        assert.equal(saved()[2].settings.boxes, true);
        assert.equal(saved()[2].settings.trails, false);
        assert.equal(saved()[2].selection.primary.payloadType, 'ObjectTracks');

        // Configure gaze before its model has ever emitted metadata.
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = 'gaze';
        get('overlayFeature').fire('change');
        assert.equal(get('overlaySourceField').hidden, true);
        assert.equal(get('overlaySourceDetails').hidden, true);
        assert.equal(get('saveOverlayBtn').disabled, false);
        setStyle('range', '0.13');
        get('overlayForm').fire('submit');
        assert.equal(saved()[3].selection.primary, null);
        assert.equal(saved()[3].settings.opacity, 0.13);
        const gazeA = {payloadType: 'GazeMeasurements', contentType: 'eyeYawPitch', model: 'gaze A', detections: []};
        const gazeB = {...gazeA, model: 'gaze B'};
        emit([gazeA, gazeB]);
        assert.equal(saved()[3].selection.primary, null);
        const gazeCard = get('overlayList').children.at(-1);
        assert.ok(gazeCard.textContent.includes('Choose a source'));
        find(gazeCard, (element) => element.tag === 'button' && element.textContent === 'Change source…').fire('click');
        assert.equal(get('overlayOutput').value, '');
        assert.equal(get('saveOverlayBtn').disabled, true);
        setStyle('range', '0.29');
        get('overlayOutput').value = sourceKey(outputSource(gazeB));
        get('overlayOutput').fire('change');
        assert.equal(styleInput('range').value, '0.29');
        get('cancelOverlayBtn').fire('click');
        assert.equal(saved()[3].selection.primary, null);
        assert.equal(saved()[3].settings.opacity, 0.13);

        // A cancelled editor must not bind another waiting overlay or a new one.
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = 'gaze';
        get('overlayFeature').fire('change');
        get('overlayOutput').value = sourceKey(outputSource(gazeB));
        get('overlayOutput').fire('change');
        get('cancelOverlayBtn').fire('click');
        find(gazeCard, (element) => element.tag === 'button' && element.textContent === 'Change source…').fire('click');
        assert.equal(get('overlayOutput').value, '');
        assert.equal(get('saveOverlayBtn').disabled, true);
        assert.equal(styleInput('range').value, '0.13');
        get('overlayForm').fire('submit');
        assert.equal(saved()[3].selection.primary, null);
        get('overlayOutput').value = sourceKey(outputSource(gazeB));
        get('overlayOutput').fire('change');
        // Discovery within this editor session must preserve the explicit choice.
        emit([gazeA, gazeB, {...gazeA, model: 'gaze C'}]);
        assert.equal(get('overlayOutput').value, sourceKey(outputSource(gazeB)));
        get('cancelOverlayBtn').fire('click');
        get('addOverlayBtn').fire('click');
        assert.equal(get('overlayOutput').value, '');
        assert.equal(get('saveOverlayBtn').disabled, true);
        get('cancelOverlayBtn').fire('click');

        // Automatic binding updates the saved source without resetting unsaved editor styles.
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = 'camera-contact';
        get('overlayFeature').fire('change');
        setStyle('range', '0.13');
        get('overlayForm').fire('submit');
        const contactCard = get('overlayList').children.at(-1);
        find(contactCard, (element) => element.tag === 'button' && element.textContent === 'Change source…').fire('click');
        setStyle('range', '0.27');
        const contact = {payloadType: 'CameraContacts', contentType: 'cameraContact', model: 'contact', detections: []};
        emit([contact]);
        assert.equal(get('overlayList').children.at(-1), contactCard);
        assert.equal(styleInput('range').value, '0.27');
        assert.deepEqual(saved()[4].selection.primary, outputSource(contact));
        assert.equal(saved()[4].settings.opacity, 0.13);
        get('cancelOverlayBtn').fire('click');
        assert.equal(saved()[4].settings.opacity, 0.13);
        window.fire('metadata-connection', {detail: {connected: false}});
        emit([{...contact, model: 'different contact source'}]);
        assert.deepEqual(saved()[4].selection.primary, outputSource(contact));
        assert.ok(contactCard.textContent.includes('Waiting for source'));
        // Removing a different row does not collapse an already expanded overlay.
        const remove = find(contactCard.children[0], (element) => element.className === 'overlay-remove');
        const remainingCard = get('overlayList').children[0];
        remove.fire('click');
        assert.equal(saved().length, 4);
        assert.equal(get('overlayList').children[0], remainingCard, 'removing a row preserves other controls');
        assert.equal(find(get('overlayList').children[0], (element) => element.className === 'overlay-settings').hidden, false);

        // A source from another feature must not silently select the first match.
        window.fire('metadata-connection', {detail: {connected: false}});
        emit([gazeA, first, second]);
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = 'gaze';
        get('overlayFeature').fire('change');
        assert.equal(get('overlayOutput').value, sourceKey(outputSource(gazeA)));
        get('overlayFeature').value = 'bounding-boxes';
        get('overlayFeature').fire('change');
        assert.equal(get('overlayOutput').value, '');
        assert.equal(get('overlayOutput').options[0].textContent, 'Choose a source');
        assert.equal(get('saveOverlayBtn').disabled, true);
        get('overlayForm').fire('submit');
        assert.equal(saved().length, 4);
        get('overlayOutput').value = secondKey;
        get('overlayOutput').fire('change');
        emit([gazeA, first, second, {...first, engine: 'third engine'}]);
        assert.equal(get('overlayOutput').value, secondKey);
        assert.equal(get('saveOverlayBtn').disabled, false);
        get('overlayForm').fire('submit');
        assert.equal(sourceKey(saved().at(-1).selection.primary), secondKey);
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = 'gaze';
        get('overlayFeature').fire('change');
        assert.equal(get('overlayOutput').value, sourceKey(outputSource(gazeA)));
        assert.equal(get('saveOverlayBtn').disabled, false);
        get('cancelOverlayBtn').fire('click');
        // Live discovery must never replace the displayed frame's matched data.
        const drawn = [];
        OVERLAY_FEATURES.find(feature => feature.id === 'bounding-boxes').render = (_target, result) => {
            drawn.push(...result.items.map(item => item.data.uuid));
        };
        const matched = {...second, detections: [{type: 'Rect', data: {uuid: 'matched'}}]};
        emit([matched]);
        animationFrame();
        assert.deepEqual(drawn, []);
        window.fire('video-frame-results', {detail: {layers: [matched]}});
        assert.ok(drawn.length > 0);
        assert.ok(drawn.every(id => id === 'matched'));
        drawn.length = 0;
        emit([{...second, detections: [{type: 'Rect', data: {uuid: 'newer-live'}}]}]);
        animationFrame();
        assert.ok(drawn.length > 0);
        assert.ok(drawn.every(id => id === 'matched'));
        drawn.length = 0;
        // A valid paused/low-FPS frame must not expire between video callbacks.
        now += 1000;
        animationFrame();
        assert.ok(drawn.length > 0);
        drawn.length = 0;
        const beforeClear = clears;
        window.fire('video-frame-results', {detail: null});
        assert.equal(clears, beforeClear + 1);
        assert.ok(drawn.length > 0);
        assert.ok(drawn.every(id => id === 'matched'));
        drawn.length = 0;
        now += 99;
        window.fire('video-frame-results', {detail: null});
        assert.ok(drawn.length > 0);
        drawn.length = 0;
        now += 1;
        animationFrame();
        assert.deepEqual(drawn, [], 'repeated misses must not extend the 100 ms hold');
        now += 100;
        window.fire('video-frame-results', {detail: null});
        animationFrame();
        assert.deepEqual(drawn, []);

        const next = {...matched, detections: [{type: 'Rect', data: {uuid: 'next'}}]};
        window.fire('video-frame-results', {detail: {layers: [next]}});
        assert.ok(drawn.length > 0);
        assert.ok(drawn.every(id => id === 'next'));
        drawn.length = 0;
        window.fire('video-frame-results', {detail: null});
        now += 50;
        drawn.length = 0;
        window.fire('video-frame-results', {detail: {layers: [second]}});
        assert.deepEqual(drawn, [], 'a valid empty detection clears immediately');
        animationFrame();
        assert.deepEqual(drawn, []);

        window.fire('video-frame-results', {detail: {layers: [matched]}});
        window.fire('video-frame-results', {detail: null});
        now += 50;
        window.fire('video-frame-results', {detail: {layers: [next]}});
        drawn.length = 0;
        now += 100;
        animationFrame();
        assert.ok(drawn.length > 0, 'fresh metadata cancels the pending expiry');
        assert.ok(drawn.every(id => id === 'next'));

        drawn.length = 0;
        get('video').fire('emptied');
        assert.deepEqual(drawn, [], 'stream replacement/reconnect clears immediately');
        animationFrame();
        assert.deepEqual(drawn, []);
        window.fire('video-frame-results', {detail: {layers: [matched]}});
        drawn.length = 0;
        window.fire('video-frame-reset');
        assert.deepEqual(drawn, [], 'invalid matched metadata clears immediately');
        animationFrame();
        assert.deepEqual(drawn, []);

        window.fire('video-frame-results', {detail: {layers: [matched]}});
        window.fire('video-frame-results', {detail: null});
        drawn.length = 0;
        window.fire('pipeline-stopped');
        assert.deepEqual(drawn, [], 'stopping clears retained overlays immediately');
        animationFrame();
        assert.deepEqual(drawn, []);

        // All visual features share the same bounded hold.
        let trackedDraws = 0;
        OVERLAY_FEATURES.find(feature => feature.id === 'tracked-objects').render = () => { trackedDraws++; };
        window.fire('video-frame-results', {detail: {layers: [matched, tracked]}});
        assert.ok(trackedDraws > 0);
        trackedDraws = 0;
        drawn.length = 0;
        window.fire('video-frame-results', {detail: null});
        assert.ok(drawn.length > 0);
        assert.ok(trackedDraws > 0);
        now += 100;
        drawn.length = 0;
        trackedDraws = 0;
        animationFrame();
        assert.deepEqual(drawn, []);
        assert.equal(trackedDraws, 0, 'other features expire with the same deadline');
        const other = {...first, detections: [{type: 'Rect', data: {uuid: 'other'}}]};
        window.fire('video-frame-results', {detail: {layers: [matched, other, tracked]}});
        drawn.length = 0;
        trackedDraws = 0;
        animationFrame();
        const unchangedDraws = [...drawn];
        assert.equal(saved()[0].enabled, false);
        cardButton('Change source…').fire('click');
        get('overlayOutput').value = secondKey;
        get('overlayOutput').fire('change');
        drawn.length = 0;
        trackedDraws = 0;
        get('overlayForm').fire('submit');
        animationFrame();
        assert.deepEqual(drawn, unchangedDraws, 'editing a hidden overlay preserves the paused frame');
        assert.equal(trackedDraws, 1, 'other overlay features keep drawing without a new frame');
        const editedVisible = find(get('overlayList').children[0], element => element.role === 'switch');
        editedVisible.checked = true;
        editedVisible.fire('change');
        drawn.length = 0;
        animationFrame();
        assert.deepEqual(drawn, ['matched', ...unchangedDraws], 'the new source resolves against the preserved frame');
        window.fire('video-frame-results', {detail: null});
        now += 50;
        cardButton('Change source…').fire('click');
        get('overlayOutput').value = firstKey;
        get('overlayOutput').fire('change');
        get('overlayForm').fire('submit');
        drawn.length = 0;
        animationFrame();
        assert.deepEqual(drawn, ['other', ...unchangedDraws], 'editing during a hold preserves the shared frame');
        now += 50;
        drawn.length = 0;
        trackedDraws = 0;
        animationFrame();
        assert.deepEqual(drawn, [], 'editing does not renew the hold deadline');
        assert.equal(trackedDraws, 0);
        // Semantic legends follow matched frames and do not rebuild for reordered classes.
        let releases = 0;
        OVERLAY_FEATURES.push({...semanticSegmentation, render() {},
            release(overlay) { releases++; semanticSegmentation.release(overlay); }});
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = 'semantic-segmentation';
        get('overlayFeature').fire('change');
        assert.equal(styleInput('range').value, '0.5');
        assert.equal(styleInput('color'), undefined);
        get('overlayForm').fire('submit');
        const semanticCard = get('overlayList').children.at(-1);
        const legend = find(semanticCard, element => element.className === 'overlay-legend');
        const parent = {payloadType: 'FrameContext', detections: [{type: 'VideoFrame', data: {
            uuid: '42', originalWidth: 3, originalHeight: 1,
        }}]};
        const mask = {payloadType: 'SemanticSegmentationMasks', contentType: 'semanticSegmentation',
            model: 'semantic', labelFamily: 'example-classes', detections: [{type: 'SemanticSegmentationMask', data: {
                parentUuid: 'unrelated', width: 3, height: 1, encoding: 1, pixels: new Uint8Array([0, 18, 0]), labelSet: 'test:classes',
                space: {frameId: 42n, width: 3, height: 1, originX: 0, originY: 0, extentWidth: 3, extentHeight: 1},
            }}]};
        emit([parent, mask]);
        assert.match(legend.textContent, /Waiting for matching video metadata/);
        assert.equal(saved().at(-1).selection.primary.model, 'semantic');
        const match = () => window.fire('video-frame-results', {detail: {layers: [parent, mask]}});
        const beforeLegend = storageWrites;
        match();
        assert.ok(find(legend, element => element.placeholder === 'Class 0'));
        assert.ok(find(legend, element => element.placeholder === 'Class 18'));
        const legendList = find(legend, element => element.className === 'overlay-legend-list');
        assert.equal(legendList.children.length, 2);
        assert.equal(find(legend, element => element.className === 'overlay-swatch'), undefined);
        assert.equal(find(legend, element => element.className === 'overlay-class-presence'), undefined);
        const classColor = find(legend, element => element['aria-label'] === 'Class 0 (0) color');
        mask.detections[0].data = {...mask.detections[0].data, pixels: new Uint8Array([18, 0, 0])};
        match();
        assert.equal(find(legend, element => element['aria-label'] === 'Class 0 (0) color'), classColor);
        mask.detections[0].data = {...mask.detections[0].data, pixels: new Uint8Array([1, 1, 1])};
        emit([parent, mask]);
        assert.equal(find(legend, element => element.className === 'overlay-legend-list'), legendList);
        match();
        assert.ok(find(legend, element => element.placeholder === 'Class 1'));
        assert.deepEqual(legendList.children.map(element => find(element, item => item.className === 'overlay-class-name').placeholder),
            ['Class 0', 'Class 1', 'Class 18'], 'new classes insert numerically without replacing existing controls');
        assert.equal(find(legendList.children[0], element => element.className === 'overlay-class-name')['aria-description'], 'Absent from masks');
        assert.equal(storageWrites, beforeLegend);
        const visible = find(semanticCard, element => element.tag === 'input' && element.role === 'switch');
        const beforeHide = releases;
        visible.checked = false;
        visible.fire('change');
        assert.ok(releases > beforeHide, 'hide releases immediately, without an animation frame');
        assert.match(legend.textContent, /Overlay hidden/);
        const class1Name = find(legendList.children[1], element => element.className === 'overlay-class-name');
        assert.equal(class1Name['aria-description'], 'Present in masks', 'visibility must not change metadata presence');
        mask.detections[0].data = {...mask.detections[0].data, pixels: new Uint8Array([18, 18, 18])};
        match();
        assert.equal(class1Name['aria-description'], 'Absent from masks', 'hidden overlays still follow matched metadata');
        assert.equal(find(legendList.children[2], element => element.className === 'overlay-class-name')['aria-description'], 'Present in masks');
        visible.checked = true;
        visible.fire('change');
        assert.ok(find(legend, element => element.placeholder === 'Class 1'));
        window.fire('video-frame-results', {detail: null});
        assert.equal(class1Name['aria-description'], 'Absent from masks', 'legends follow the retained overlay');
        assert.equal(find(legendList.children[2], element => element.className === 'overlay-class-name')['aria-description'], 'Present in masks');
        now += 100;
        animationFrame();
        assert.match(legend.textContent, /Waiting for matching video metadata/);
        assert.equal(class1Name['aria-description'], 'Unavailable', 'missing metadata is not evidence of absence');
        window.fire('video-frame-results', {detail: {layers: [parent, {...mask, detections: []}]}});
        assert.match(legend.textContent, /No class map/);
        assert.equal(class1Name['aria-description'], 'Absent from masks', 'an explicit empty result is distinct from missing metadata');
        match();
        assert.equal(class1Name['aria-description'], 'Absent from masks', 'valid metadata restores known absence');
        assert.equal(find(legendList.children[2], element => element.className === 'overlay-class-name')['aria-description'], 'Present in masks');
        get('video').fire('emptied');
        assert.equal(class1Name['aria-description'], 'Unavailable', 'video reset clears legend presence immediately');
        match();
        assert.deepEqual(saved().at(-1).settings, {opacity: 0.5, classes: {}});
        const beforeClassPreview = storageWrites;
        classColor.value = '#123456';
        classColor.fire('input');
        assert.equal(storageWrites, beforeClassPreview);
        classColor.fire('change');
        assert.deepEqual(saved().at(-1).settings.classes[0], {enabled: true, color: '#123456', opacity: 1});
        const classVisible = find(legend, element => element['aria-label'] === 'Class 0 (0) visible');
        classVisible.checked = false;
        classVisible.fire('change');
        assert.equal(saved().at(-1).settings.classes[0].enabled, false);
        const className = find(legend, element => element['aria-label'] === 'Class 0 name');
        className.value = 'person';
        className.fire('input');
        match();
        assert.equal(find(legend, element => element['aria-label'] === 'Class 0 name'), className);
        assert.equal(className.value, 'person');
        className.fire('change');
        assert.equal(saved().at(-1).settings.classes[0].label, 'person');
        classColor.value = '#abcdef';
        classColor.fire('input');
        classColor.fire('change');
        assert.equal(saved().at(-1).settings.classes[0].label, 'person', 'style edits preserve the custom name');
        className.value = '';
        className.fire('input');
        className.fire('change');
        assert.equal(saved().at(-1).settings.classes[0].label, undefined);
        className.value = 'person';
        className.fire('input');
        className.fire('change');
        find(legend, element => element.tag === 'button' && element.textContent === 'Reset labels').fire('click');
        assert.equal(className.value, '');
        assert.deepEqual(saved().at(-1).settings.classes[0], {enabled: false, color: '#abcdef', opacity: 1});
        classColor.value = '#123456';
        classColor.fire('input');
        classColor.fire('change');
        assert.equal(saved().at(-1).settings.classes[0].label, undefined, 'subsequent edits cannot restore a reset label');
        // The documented legend-without-controls contract still renders real swatches and presence.
        OVERLAY_FEATURES.push({...semanticSegmentation, id: 'test-legend', classControls: undefined, render() {},
            legend: () => ({entries: [{id: 7, label: 'Seven', color: '#123456', present: true}], message: ''})});
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = 'test-legend';
        get('overlayFeature').fire('change');
        get('overlayForm').fire('submit');
        const readOnly = find(get('overlayList').children.at(-1), element => element.className === 'overlay-legend');
        assert.equal(find(readOnly, element => element.className === 'overlay-swatch').style['--overlay-color'], '#123456');
        assert.equal(find(readOnly, element => element.className === 'overlay-class-name').textContent, 'Seven');
        assert.equal(find(readOnly, element => element.className === 'overlay-class-presence').textContent, 'In frame');
        match();
        const beforeDisconnect = releases;
        window.fire('metadata-connection', {detail: {connected: false}});
        assert.ok(releases > beforeDisconnect, 'disconnect releases without waiting for RAF');
        match();
        const beforeMissing = releases;
        window.fire('video-frame-results', {detail: {layers: [parent]}});
        assert.ok(releases > beforeMissing, 'missing source releases immediately');
        match();
        const beforeRemove = releases;
        find(semanticCard, element => element.className === 'overlay-remove').fire('click');
        assert.ok(releases > beforeRemove, 'remove releases without waiting for RAF');
    } finally {
        OVERLAY_FEATURES.splice(0, OVERLAY_FEATURES.length, ...registered);
        for (const [name, descriptor] of Object.entries(originals)) {
            if (descriptor) Object.defineProperty(globalThis, name, descriptor);
            else delete globalThis[name];
        }
    }
});

test('effective ROI follows only displayed matches through holds, redraws, resets and paused video', async () => {
    const originals = Object.fromEntries(['document', 'window', 'Option', 'performance']
        .map(name => [name, Object.getOwnPropertyDescriptor(globalThis, name)]));
    const html = await readFile(new URL('../content/index.html', import.meta.url), 'utf8');
    const elements = new Map([...html.matchAll(/<(\w+)\b[^>]*\bid="([^"]+)"[^>]*>/g)]
        .map(([, tag, id]) => [id, new Element(tag)]));
    const get = id => elements.get(id);
    const storage = new Map([[OVERLAY_STORAGE_KEY, JSON.stringify({version: 3, overlays: []})]]);
    const window = new Element('window');
    window.localStorage = {getItem: key => storage.get(key) ?? null, setItem: (key, value) => storage.set(key, value)};
    let animationFrame;
    window.requestAnimationFrame = callback => { animationFrame = callback; };
    const drawn = [], stack = [];
    const context = {globalAlpha: 1, setTransform() {}, clearRect() { drawn.length = 0; },
        save() { stack.push({strokeStyle: this.strokeStyle, globalAlpha: this.globalAlpha}); },
        restore() { Object.assign(this, stack.pop()); }, beginPath() {}, rect() {}, clip() {}, setLineDash() {},
        strokeRect(...rect) { drawn.push({rect, color: this.strokeStyle}); },
        measureText: text => ({width: text.length * 8}), fillRect() {}, fillText() {}};
    Object.assign(get('clientOsdCanvas'), {width: 640, height: 480, clientWidth: 640, clientHeight: 480, getContext: () => context});
    Object.assign(get('video'), {videoWidth: 640, videoHeight: 480, requestVideoFrameCallback() {}});
    globalThis.window = window;
    let now = 1000;
    globalThis.performance = {now: () => now};
    globalThis.document = Object.assign(new Element('document'), {getElementById: get, createElement: tag => new Element(tag)});
    globalThis.Option = class extends Element {
        constructor(text, value) { super('option'); this.textContent = text; this.value = value; }
    };
    const roi = {payloadType: 'InferenceRegion', inferElementId: 'stage',
        producer: {instanceId: 'stage', component: 'gstreamer/opkinfer', implementation: 'inference-region'},
        detections: [{type: 'InferenceRegion', data: {spatialValid: true, explicitlyConfigured: true,
            frameId: '7', frameWidth: 640, frameHeight: 480, x: 160, y: 120, width: 320, height: 120}}]};
    const boxes = {payloadType: 'BoxDetections', producer: {instanceId: 'boxes'},
        detections: [{type: 'Rect', data: {uuid: '1', x: 1, y: 2, width: 10, height: 20, frameWidth: 640, frameHeight: 480}}]};
    const first = {layers: [roi, boxes]};
    storage.set(OVERLAY_STORAGE_KEY, JSON.stringify({version: 3, overlays: [{featureId: 'inference-region',
        selection: {primary: outputSource(roi)}, enabled: false, settings: {color: '#123456', opacity: .4}}]}));
    const live = frame => window.fire('metadata-message', {detail: {frame_results: frame}});
    const match = frame => window.fire('video-frame-results', {detail: frame});
    const add = id => {
        get('addOverlayBtn').fire('click');
        get('overlayFeature').value = id;
        get('overlayFeature').fire('change');
        assert.equal(get('saveOverlayBtn').disabled, false);
        get('overlayForm').fire('submit');
    };
    try {
        const {getDisplayedFrameIndex, setInferenceRegionEditing} = await import('../src/client-osd.js?inference-region');
        live(first);
        add('bounding-boxes');
        assert.ok(!get('overlayFeature').options.some(option => option.value === 'inference-region'));
        animationFrame();
        assert.deepEqual(drawn, [], 'discovery alone cannot produce a displayed ROI');
        assert.equal(getDisplayedFrameIndex(), null);
        const saved = () => JSON.parse(storage.get(OVERLAY_STORAGE_KEY)).overlays[0];
        assert.equal(saved().selection.primary.producerInstanceId, 'boxes');
        match(first);
        assert.equal(getDisplayedFrameIndex().frame, first);
        assert.deepEqual(drawn.map(item => item.rect), [[160, 120, 320, 120], [1, 2, 10, 20]]);
        const stageColor = roiColor({producerId: 'stage', inferId: 'stage'});
        assert.equal(drawn[0].color, stageColor, 'retired hidden/color preferences cannot suppress the current ROI');
        // Both status rows and an open editor are refreshed once per stable matched frame.
        const checkbox = find(get('overlayList'), element => element.role === 'switch');
        let statusUpdates = 0, draftUpdates = 0, checked = checkbox.checked, disabled;
        Object.defineProperty(checkbox, 'checked', {get: () => checked, set: value => { checked = value; statusUpdates++; }});
        get('addOverlayBtn').fire('click');
        Object.defineProperty(get('saveOverlayBtn'), 'disabled', {get: () => disabled, set: value => { disabled = value; draftUpdates++; }});
        statusUpdates = draftUpdates = 0;
        match(first);
        assert.equal(statusUpdates, 1);
        assert.equal(draftUpdates, 1);
        statusUpdates = draftUpdates = 0;
        match(null);
        assert.equal(statusUpdates, 1, 'unmatched frames still refresh statuses');
        assert.equal(draftUpdates, 1, 'unmatched frames still refresh the draft');
        get('cancelOverlayBtn').fire('click');
        match(first);
        const preferences = storage.get(OVERLAY_STORAGE_KEY);
        setInferenceRegionEditing({producerId: 'stage', inferId: 'other'});
        assert.equal(drawn.length, 2, 'editing another identity cannot hide this ROI');
        setInferenceRegionEditing({producerId: 'stage', inferId: 'stage'});
        assert.deepEqual(drawn.map(item => item.rect), [[1, 2, 10, 20]], 'only the edited ROI is replaced by interactive drawing');
        assert.equal(storage.get(OVERLAY_STORAGE_KEY), preferences);
        setInferenceRegionEditing(null);
        assert.deepEqual(drawn.map(item => item.rect), [[160, 120, 320, 120], [1, 2, 10, 20]]);
        now += 60000;
        animationFrame();
        assert.equal(drawn.length, 2, 'a paused matched frame does not expire by wall clock');
        assert.equal(getDisplayedFrameIndex().frame, first);
        const second = {layers: [{...roi, detections: [{type: 'InferenceRegion', data: {
            ...roi.detections[0].data, x: 320, width: 160, height: 240}}]}, boxes]};
        live(second);
        animationFrame();
        assert.deepEqual(drawn[0].rect, [160, 120, 320, 120], 'independent packets do not overwrite matched geometry');
        match(null);
        assert.equal(getDisplayedFrameIndex(), null, 'held geometry is not exposed as current');
        assert.deepEqual(drawn.map(item => item.rect), [[1, 2, 10, 20]], 'ROI disappears on the first miss, boxes hold');
        now += 99;
        live(second);
        animationFrame();
        assert.deepEqual(drawn.map(item => item.rect), [[1, 2, 10, 20]], 'style redraw cannot revive held ROI');
        match(null);
        now += 1;
        animationFrame();
        assert.deepEqual(drawn, [], 'other overlays still expire at the original 100 ms deadline');
        match(second);
        assert.equal(getDisplayedFrameIndex().frame, second);
        assert.deepEqual(drawn[0], {rect: [320, 120, 160, 240], color: stageColor});
        // Even fresh independent discovery of an invalid layer must not replace displayed status.
        live({layers: [{...roi, status: 'invalid'}]});
        animationFrame();
        assert.deepEqual(drawn[0].rect, [320, 120, 160, 240]);
        match(null);
        animationFrame();
        assert.deepEqual(drawn.map(item => item.rect), [[1, 2, 10, 20]]);
        match({layers: [{...roi, status: 'invalid'}, boxes]});
        assert.deepEqual(drawn.map(item => item.rect), [[1, 2, 10, 20]]);
        match({layers: [boxes]});
        assert.deepEqual(drawn.map(item => item.rect), [[1, 2, 10, 20]], 'missing ROI is not full frame');
        for (const reset of [() => window.fire('video-frame-reset'), () => get('video').fire('emptied'),
            () => window.fire('pipeline-stopped'), () => window.fire('metadata-connection', {detail: {connected: false}})]) {
            match(first);
            assert.equal(drawn.length, 2);
            reset();
            assert.equal(getDisplayedFrameIndex(), null);
            assert.deepEqual(drawn, []);
            live(second);
            animationFrame();
            assert.deepEqual(drawn, [], 'live discovery cannot undo a reset');
        }
        const excluded = {...first, exclusions: [{source: 'boxes', payloadType: 'open_perception_kit.metadata.BoxDetections', ids: ['1']}]};
        match(excluded);
        assert.equal(drawn.length, 1, 'excluded detections stay hidden alongside the ROI');
        get('showExcludedDetections').checked = true;
        get('showExcludedDetections').fire('change');
        match(excluded);
        assert.equal(drawn.length, 2, 'new matched frames retain the Show excluded setting');
        assert.equal(getDisplayedFrameIndex().byPayload.get('BoxDetections')[0].items[0].data.excluded, true);
        get('showExcludedDetections').checked = false;
        get('showExcludedDetections').fire('change');
        delete get('video').requestVideoFrameCallback;
        match(first);
        animationFrame();
        assert.deepEqual(drawn, [], 'unsupported browsers cannot render even an injected matched event');
        assert.equal(getDisplayedFrameIndex(), null);
        assert.deepEqual(Object.keys(saved()).sort(), ['enabled', 'featureId', 'selection', 'settings']);
        assert.equal(JSON.parse(storage.get(OVERLAY_STORAGE_KEY)).overlays.filter(overlay => overlay.featureId === 'inference-region').length, 0);
        assert.equal(storage.size, 1, 'only presentation preferences are persisted');
    } finally {
        for (const [name, descriptor] of Object.entries(originals)) {
            if (descriptor) Object.defineProperty(globalThis, name, descriptor);
            else delete globalThis[name];
        }
    }
});
