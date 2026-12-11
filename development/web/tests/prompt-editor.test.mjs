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
import {PromptSession} from '../src/prompt-session.js';
import {PromptPanels} from '../src/prompt-panels.js';
import {PromptPanel} from '../src/prompt-panel.js';

const boxFormat = {format: 'BPRM', major: 1, minor: 0};
const textFormat = {format: 'TPRM', major: 1, minor: 0, maxGroups: 4,
    maxDescriptionBytes: 32, maxSerializedBytes: 4096};
const visualFormat = {format: 'VPRM', major: 1, minor: 0, maxReferenceDimension: 100,
    maxReferenceBytes: 30000, maxSerializedBytes: 65536};

function target(name, formats = [boxFormat]) {
    return {target: name, target_binding: name + '-binding', destination_element: name + '-element', infer_id: name, inference_instance: 'infer',
        source_name: 'video', formats, route_supported: true};
}

function ack(session, name, accepted = true) {
    const {request, commandId, command} = session.state(name).pending;
    return {type: 'prompt_ack', target: name, command_id: commandId, command, session_id: session.sessionId,
        version: 1, request_id: String(request.requestId), revision: String(request.revision), accepted, reason: 'Busy'};
}

test('same display name cards have separate request identities and one command in flight per socket', () => {
    const names = ['sam-1', 'sam-2'];
    const sent = [];
    const session = new PromptSession(wire => { sent.push(wire); return true; });
    const targets = names.map(name => ({...target(name), displayName: 'MobileSAM'}));
    session.capabilities({version: 1, session_id: 's', targets});
    const box = {left: 0.1, top: 0.2, right: 0.6, bottom: 1};
    assert.ok(session.command(names[0], 'submit', box));
    assert.equal(sent[0].target_binding, targets[0].target_binding);
    assert.equal(session.command(names[1], 'submit', box), false);
    const first = ack(session, names[0]);
    session.receive(first);
    assert.ok(session.command(names[1], 'submit', box));
    assert.equal(session.receive(first), false);
    session.receive(ack(session, names[1]));
    assert.notEqual(session.state(names[0]).active.requestId, session.state(names[1]).active.requestId);

    session.updateTargets([{...targets[0], route_supported: false, formats: []}, targets[1]]);
    assert.ok(session.command(names[0], 'cancel'));
    assert.equal(sent.at(-1).request_id, String(session.state(names[0]).active.requestId));
    session.receive(ack(session, names[0]));
    assert.ok(session.state(names[1]).active);
    session.updateTargets([{...targets[1], target_binding: 'replacement-binding'}]);
    assert.equal(session.state(names[1]).active, null);
    session.updateTargets([]);
    assert.equal(session.states.size, 0);
});

test('format switching leaves the active revision intact until acknowledgement and accepts empty matches', () => {
    const route = target('yolo', [textFormat, visualFormat]);
    const session = new PromptSession(() => true);
    session.capabilities({version: 1, session_id: 's', targets: [route]});
    const state = session.state('yolo');
    const reference = {number: 1, width: 1, height: 1, pixels: new Uint8Array(3)};
    const example = {reference, box: {left: 0, top: 0, right: 1, bottom: 1}};
    session.command('yolo', 'submit', 'person', 'TPRM');
    session.receive(ack(session, 'yolo'));
    session.command('yolo', 'submit', example, 'VPRM');
    assert.equal(state.applied, 'person');
    session.receive(ack(session, 'yolo', false));
    assert.equal(state.active.revision, 1n);
    session.command('yolo', 'submit', example, 'VPRM');
    session.receive(ack(session, 'yolo'));
    assert.deepEqual(state.applied, {snapshotNumber: 1, box: example.box});
    session.command('yolo', 'submit', 'dog', 'TPRM');
    const panel = {state, target: route, render() {}};
    const view = {session, panels: new Map([['yolo', panel]])};
    const frame = revision => ({layers: [{payloadType: 'PromptAssociation', inferElementId: route.infer_id,
        producer: {instanceId: 'parse', component: 'postprocess'}, detections: [{data: {application: 0,
            sessionId: 's', requestId: '1', revision, parentId: '42', inferenceInstance: 'infer', sourceName: 'video',
            matches: []}}]}]});
    PromptPanels.prototype.observe.call(view, frame('3'));
    assert.equal(state.observed, false);
    assert.equal(state.pending.observed, true);
    session.receive(ack(session, 'yolo'));
    assert.equal(state.observed, true);
    PromptPanels.prototype.observe.call(view, frame('2'));
    assert.equal(state.observed, true);
});

test('panel keeps a newer text draft visible when an earlier submission succeeds or fails', () => {
    const route = target('yolo', [textFormat]);
    const session = new PromptSession(() => true);
    session.capabilities({version: 1, session_id: 's', targets: [route]});
    const controls = ['format', 'categories', 'left', 'top', 'right', 'bottom', 'capture', 'draw', 'apply', 'clear'];
    const fields = Object.fromEntries(controls.map(name => [name, {setAttribute() {}}]));
    const sections = Object.fromEntries(['text', 'coordinates', 'draw', 'reference', 'status'].map(name => [name, {}]));
    fields.format.value = 'TPRM';
    const panel = Object.assign(Object.create(PromptPanel.prototype), {target: route, fields, sections,
        drafts: {TPRM: 'person', VPRM: {}}, panels: {session, liveAvailable: () => true, paint() {}, video: {readyState: 4}}});

    session.command('yolo', 'submit', panel.draft, panel.mode);
    panel.drafts.TPRM = 'dog';
    session.receive(ack(session, 'yolo'));
    panel.render();
    assert.match(sections.status.textContent, /Changes not applied yet/);
    assert.equal(fields.apply.disabled, false);
    assert.equal(fields.clear.disabled, false);
    session.command('yolo', 'submit', panel.draft, panel.mode);
    session.receive(ack(session, 'yolo', false));
    panel.render();
    assert.match(sections.status.textContent, /Busy/);
    assert.equal(panel.state.applied, 'person');
    session.command('yolo', 'submit', panel.draft, panel.mode);
    session.receive(ack(session, 'yolo'));
    panel.render();
    assert.match(sections.status.textContent, /Changes applied/);
    assert.equal(fields.apply.disabled, true);
});

test('inactive coordinates do not validate text and capture follows pause state', () => {
    const route = target('yolo', [textFormat, visualFormat]);
    const session = new PromptSession(() => true);
    session.capabilities({version: 1, session_id: 's', targets: [route]});
    const controls = ['format', 'categories', 'left', 'top', 'right', 'bottom', 'capture', 'draw', 'apply', 'clear'];
    const fields = Object.fromEntries(controls.map(name => [name, {setAttribute() {}}]));
    const sections = Object.fromEntries(['text', 'coordinates', 'draw', 'reference', 'status'].map(name => [name, {}]));
    const panel = Object.assign(Object.create(PromptPanel.prototype), {target: route, fields, sections,
        drafts: {TPRM: 'bus', VPRM: {reference: {number: 1}}}, panels: {session, liveAvailable: () => true, paint() {}, video: {readyState: 4}}});

    fields.left.value = 1.2;
    fields.format.value = 'TPRM';
    panel.render();
    assert.equal(fields.left.disabled, true);
    assert.equal(fields.apply.disabled, false);
    fields.format.value = 'VPRM';
    try {
        globalThis.OPK_FEED_PAUSED = true;
        panel.render();
        assert.equal(fields.left.disabled, false);
        assert.equal(fields.capture.disabled, true);
        globalThis.OPK_FEED_PAUSED = false;
        panel.render();
        assert.equal(fields.capture.disabled, false);
    } finally {
        delete globalThis.OPK_FEED_PAUSED;
    }
});

test('only the drawing card receives a drag, using the current displayed image rectangle', () => {
    const boxes = [];
    let width = 200;
    const surface = {getBoundingClientRect: () => ({width, height: 200, left: 0, top: 0}),
        setPointerCapture() {}};
    const unrelated = {...surface};
    const panels = {surface, video: {videoWidth: 200, videoHeight: 100},
        drawing: {mode: 'BPRM', updateBox: box => boxes.push(box)}};
    PromptPanels.prototype.bindDrawing.call(panels, surface);
    PromptPanels.prototype.bindDrawing.call(panels, unrelated);
    const down = (x, y) => ({button: 0, pointerId: 2, clientX: x, clientY: y, preventDefault() {}});
    unrelated.onpointerdown(down(50, 50));
    surface.onpointerdown(down(50, 20));
    assert.equal(panels.pointer, undefined);
    surface.onpointerdown(down(50, 75));
    unrelated.onpointermove(down(150, 125));
    assert.equal(boxes.length, 0);
    surface.onpointermove(down(150, 125));
    assert.deepEqual(boxes[0], {left: .25, top: .25, right: .75, bottom: .75});
    width = 400;
    surface.onpointermove(down(300, 150));
    assert.deepEqual(boxes[1], boxes[0]);
});

test('mounting a card restores its numeric fields without selecting it for drawing', () => {
    const fields = Object.fromEntries(['left', 'top', 'right', 'bottom'].map(edge => [edge, {}]));
    PromptPanel.prototype.showDraft.call({mode: 'BPRM', draft: {left: 0, top: .25, right: .8, bottom: 1}, fields,
        edited() { assert.fail('Mounting or refreshing a card must preserve ownership of another card’s drag'); }});
    assert.equal(fields.left.value, 0);
    assert.equal(fields.top.value, .25);
});

test('ROI editing suspends live prompt drawing without cancelling the accepted prompt', () => {
    const previousDocument = globalThis.document, previousStyle = globalThis.getComputedStyle;
    const roi = {checked: false};
    const sent = [];
    const session = new PromptSession(message => { sent.push(message); return true; });
    const route = target('yolo', [textFormat]);
    session.capabilities({version: 1, session_id: 's', targets: [route]});
    session.command('yolo', 'submit', 'person', 'TPRM');
    session.receive(ack(session, 'yolo'));
    const active = session.state('yolo').active;
    const panels = Object.assign(Object.create(PromptPanels.prototype), {
        session, video: {videoWidth: 640, videoHeight: 480}, panels: new Map(),
        drawing: {mode: 'BPRM', node: {open: true, isConnected: true}},
        surface: {classList: {remove() {}}},
    });
    try {
        globalThis.document = {getElementById: () => roi, body: {matches: () => false}};
        globalThis.getComputedStyle = () => ({objectPosition: '50% 50%', objectFit: 'contain', transform: 'none'});
        assert.equal(panels.liveAvailable(), true);
        roi.checked = true;
        panels.refresh();
        assert.equal(panels.liveAvailable(), false);
        assert.equal(panels.drawing, null);
        assert.equal(session.state('yolo').active, active);
        assert.equal(sent.length, 1, 'opening ROI must not send prompt cancellation');
        roi.checked = false;
        assert.equal(panels.liveAvailable(), true);
    } finally {
        globalThis.document = previousDocument;
        globalThis.getComputedStyle = previousStyle;
    }
});
