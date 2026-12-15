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

import {requestPipelineInput, roiInputsAvailable} from './ctrlws.js';
import {getDisplayedFrameIndex, setInferenceRegionEditing} from './client-osd.js';
import {RoiEditorState, editableRegions} from './roi-editor-state.js';
import {ROI_FIELDS, roiKey, pointerPosition, dragRegion, hitRegion, regionHandles} from './roi-geometry.js';
import {createCoordinateMapper, drawTextChip} from './overlay-drawing.js';
import {targetKey, validTarget} from './pipeline-input-client.js';
import {roiColor, roiStageLabel} from './roi-presentation.js';

const element = id => document.getElementById(id);
const panel = element('roiEditor'), canvas = element('roiEditCanvas'), video = element('video');
const parking = element('roiEditorParking');
const editToggle = element('roiEditEnabled'), picker = element('roiPicker');
const state = new RoiEditorState();
const fields = Object.fromEntries(ROI_FIELDS.map(key => [key, element(`roi${key[0].toUpperCase()}${key.slice(1)}`)]));
let models = [], pipeline = null, host = null, ticket = null, attemptedRevision = -1, gesture = null;
let error = '';
let hoverMode = 'outside', queued = false, refreshNeeded = false, repainting = false;
let pendingPointer = null, pointerTarget = null, pickerSnapshot = null;
let animationFrame = null;
// Unacknowledged writes survive editor/disconnect changes, not retired configurations.
const unknownOutcomes = new Map();
const requestKey = input => JSON.stringify([targetKey(input.target), input.configurationId]);

function retireUnknownOutcomes() {
    if (!pipeline || !roiInputsAvailable() || !unknownOutcomes.size) return;
    const current = new Set(models.flatMap(model => model.inputPorts || []).map(requestKey));
    for (const key of unknownOutcomes.keys()) if (!current.has(key)) unknownOutcomes.delete(key);
}

function markOutcomeUnknown(input, message = 'Request no longer tracked. Read current state before making further changes.') {
    unknownOutcomes.set(requestKey(input), `Outcome unknown for ${JSON.stringify(input.target.elementPath)} (configuration ${input.configurationId}). ${message}`);
    retireUnknownOutcomes();
}

function text(node, value) { if (node.textContent !== value) node.textContent = value; }

function writeFields() {
    const value = state.pixels;
    for (const key of ROI_FIELDS) fields[key].value = value?.[key] ?? '';
}

function updateUi() {
    if (!state.target) return;
    element('roiFields').disabled = !editToggle.checked || !state.editable;
    element('roiReset').disabled = !editToggle.checked || !state.editable;
    element('roiRead').disabled = !state.canRead || state.pending;
    element('roiRead').hidden = state.known || state.pending || !state.canRead;
    const source = state.port?.source;
    text(element('roiSource'), source?.available ? `${source.width} × ${source.height} px` : 'Source size unavailable');
    const errors = state.dirty ? state.errors : {};
    for (const key of ROI_FIELDS) {
        const detail = errors[key] || '';
        fields[key].setCustomValidity(detail);
        fields[key].setAttribute('aria-invalid', String(Boolean(detail)));
        fields[key].step = '1';
        fields[key].min = '0';
        fields[key].max = source?.[key === 'x' || key === 'width' ? 'width' : 'height'] ?? '';
        text(element(`${fields[key].id}Error`), detail);
    }
    text(element('roiStatus'), state.pending ? ticket?.operation === 'set' ? 'Updating…' : 'Loading…' : state.reason || '');
    text(element('roiReportNotice'), refreshNeeded && state.dirty
        ? 'Settings changed in another client.' : '');
    const message = [state.port && unknownOutcomes.get(requestKey(state.port)), error].filter(Boolean).join(' ');
    text(element('roiError'), message);
    element('roiError').hidden = !message;
}

function refreshIfIdle() {
    if (host?.open && refreshNeeded && !state.dirty && !gesture && !pendingPointer && !pickerSnapshot
        && !state.pending && state.canRead) void request('get');
}

function cancelGesture(restore = true) {
    const waiting = pendingPointer;
    pendingPointer = null;
    if (waiting && canvas.hasPointerCapture(waiting.pointerId)) canvas.releasePointerCapture(waiting.pointerId);
    if (gesture) {
        const previous = gesture;
        gesture = null;
        if (canvas.hasPointerCapture(previous.pointerId)) canvas.releasePointerCapture(previous.pointerId);
        if (restore) { state.edit(previous.before); writeFields(); updateUi(); }
    }
    // Finish the synchronous pointer/picker/target transition before deciding whether it is idle.
    queueMicrotask(refreshIfIdle);
}

function abandonRequest() {
    const previous = ticket;
    ticket = null;
    if (previous?.operation === 'set') markOutcomeUnknown(previous.input);
    previous?.controller.abort();
}

function observe() {
    if (!state.target || !host?.open) return;
    const previousValue = roiKey(state.port?.value);
    if (state.observe(models, pipeline, roiInputsAvailable())) {
        cancelGesture(false);
        pointerTarget = null; hidePicker();
        abandonRequest();
        queued = refreshNeeded = false;
        error = '';
        writeFields();
    } else if (previousValue !== roiKey(state.port?.value) && state.reportDiffers) refreshNeeded = true;
    updateUi();
    if (state.canRead && !state.known && !ticket && attemptedRevision !== state.revision) void request('get');
    else refreshIfIdle();
}

function commit() {
    if (!state.dirty) { refreshIfIdle(); return; }
    // Detaching a focused number input during card repaint can emit change without a user commit.
    if (!editToggle.checked || repainting || !state.editable || Object.keys(state.errors).length) return;
    queued = true;
    if (!state.pending) void request('set');
}

async function request(operation, keepError = false) {
    if (!state.canRead || state.pending || operation === 'set' && (!editToggle.checked || !state.canCommit)) return;
    if (operation === 'get') refreshNeeded = false;
    cancelGesture(operation !== 'set');
    const input = state.request(operation);
    const current = {controller: new AbortController(), input, operation, revision: state.revision, editRevision: state.editRevision};
    let recover = false;
    if (operation === 'set') queued = false;
    ticket = current;
    attemptedRevision = state.revision;
    state.pending = true;
    if (!keepError) error = '';
    updateUi();
    try {
        const result = await requestPipelineInput(input, {signal: current.controller.signal});
        if (ticket !== current || !state.target) return;
        const edited = current.editRevision !== state.editRevision;
        if (!state.accept(result, current.revision, current.editRevision)) {
            state.invalidate();
            attemptedRevision = state.revision;
            writeFields();
            throw new Error('Source changed during readback. Retry after fresh state arrives.');
        }
        if (operation === 'get') unknownOutcomes.delete(requestKey(input));
        if (!edited) writeFields();
    } catch (failure) {
        if (ticket !== current || !state.target) return;
        if (failure.outcomeUnknown) markOutcomeUnknown(input, failure.message);
        error = failure.outcomeUnknown ? '' : failure.message;
        cancelGesture(false);
        pointerTarget = null; hidePicker();
        queued = refreshNeeded = false;
        state.invalidate();
        attemptedRevision = state.revision;
        writeFields();
        recover = operation === 'set'; // Read back once after failure; never retry a write.
    } finally {
        if (ticket === current) {
            ticket = null; state.pending = false; updateUi();
            armPendingGesture();
            if (recover && state.canRead) void request('get', true);
            else if (queued && state.canCommit) void request('set');
            else refreshIfIdle();
        }
    }
}

function closeEditor() {
    if (host) host.open = false;
    host = null;
    cancelGesture(false);
    abandonRequest();
    state.close();
    queued = refreshNeeded = false;
    pointerTarget = null;
    hidePicker();
    panel.hidden = true;
    parking.append(panel);
    setInferenceRegionEditing(null);
    canvas.width = canvas.height = 1;
    window.dispatchEvent(new Event('roi-editor-visibility-change'));
}

function openEditor(detail) {
    const nextHost = detail?.host;
    if (!nextHost?.open || !nextHost.isConnected) {
        if (host === nextHost) closeEditor();
        return;
    }
    if (host === nextHost) return; // Reattaching an open details node is not a new edit session.
    if (!validTarget(detail.target)) return;
    if (host && host !== nextHost) host.open = false;
    cancelGesture(false);
    abandonRequest();
    state.open(detail.target);
    queued = refreshNeeded = false;
    host = nextHost;
    error = '';
    pointerTarget = null;
    hidePicker();
    panel.setAttribute('aria-label', `Region of interest for ${detail.label}`);
    host.append(panel);
    panel.hidden = false;
    observe();
    window.dispatchEvent(new Event('roi-editor-visibility-change'));
}
window.addEventListener('roi-editor-toggle', event => openEditor(event.detail));
window.addEventListener('roi-panels-change', event => {
    repainting = event.detail.repainting;
    if (!repainting && host && !host.isConnected) closeEditor();
});
window.addEventListener('pipeline-state-change', event => {
    pipeline = event.detail;
    if (!pipeline) observe(); // Non-null reports dispatch models-change immediately afterwards.
});
window.addEventListener('models-change', event => {
    models = event.detail || [];
    retireUnknownOutcomes();
    observe();
});
window.addEventListener('pipeline-stopped', () => {
    hidePicker(); cancelGesture(false); pointerTarget = null;
    if (!state.target) return;
    queued = refreshNeeded = false;
    state.invalidate(); abandonRequest(); writeFields(); updateUi();
});
document.addEventListener('keydown', event => {
    if (event.key !== 'Escape' || event.defaultPrevented || event.isComposing || document.querySelector('dialog[open]')) return;
    if (picker.matches(':popover-open')) {
        event.preventDefault(); hidePicker();
        (host?.querySelector('summary') || editToggle).focus({preventScroll: true});
    } else if (host?.open) {
        event.preventDefault();
        const summary = host.querySelector('summary');
        closeEditor();
        summary?.focus();
    } else if (pendingPointer) {
        event.preventDefault(); cancelGesture();
    }
});
element('roiForm').addEventListener('submit', event => {
    event.preventDefault();
    commit();
});
element('roiRead').addEventListener('click', () => {
    cancelGesture(); queued = false; state.restore(); void request('get');
});
for (const field of Object.values(fields)) {
    field.addEventListener('input', () => {
        if (!editToggle.checked || !state.editable) return;
        cancelGesture(false);
        state.edit({...Object.fromEntries(ROI_FIELDS.map(key => [key, fields[key].valueAsNumber])), units: 'pixels'});
        queued = false;
        error = '';
        updateUi();
        refreshIfIdle();
    });
    field.addEventListener('change', commit);
    field.addEventListener('keydown', event => {
        if (event.key === 'Enter') { event.preventDefault(); commit(); }
    });
}
element('roiReset').addEventListener('click', () => {
    if (!editToggle.checked || !state.editable) return;
    cancelGesture(false); state.edit(null);
    error = ''; writeFields(); updateUi(); commit();
});
editToggle.addEventListener('change', () => {
    hidePicker(); cancelGesture(false); pointerTarget = null;
    queued = refreshNeeded = false;
    if (state.target) {
        abandonRequest(); state.invalidate(); writeFields(); observe();
    }
    if (animationFrame !== null) window.cancelAnimationFrame(animationFrame);
    drawEditor();
    window.dispatchEvent(new Event('roi-editor-visibility-change'));
});
// Support the native contain layout and horizontal reflection of the common video/OSD parent.
// Video-only transforms, rotation, skew and independent CSS transforms fail closed for pointer use.
function pointerGeometry() {
    if (!editToggle.checked || document.body.classList.contains('video-feed-hidden')
        || document.querySelector('dialog[open]') || video.readyState < 2
        || element('videoFreezeFrame')?.classList.contains('is-visible')) return null;
    const reference = element('clientOsdCanvas');
    const draftStyle = getComputedStyle(canvas);
    if (draftStyle.display === 'none' || draftStyle.opacity === '0' || draftStyle.transform !== 'none'
        || [draftStyle.scale, draftStyle.rotate, draftStyle.translate, draftStyle.perspective].some(value => value && value !== 'none')) return null;
    let mirrorX = false;
    for (const node of [video, reference, ...ancestors(reference.parentElement)]) {
        const style = getComputedStyle(node);
        if (style.display === 'none' || style.visibility === 'hidden' || style.opacity === '0'
            || [style.scale, style.rotate, style.translate, style.perspective].some(value => value && value !== 'none')) return null;
        if (style.transform !== 'none') {
            if (node === video || node === reference) return null;
            const matrix = new DOMMatrixReadOnly(style.transform);
            if (!matrix.is2D || ![1, -1].includes(matrix.a) || matrix.b !== 0 || matrix.c !== 0 || matrix.d !== 1) return null;
            if (matrix.a === -1) mirrorX = !mirrorX;
        }
    }
    const style = getComputedStyle(video);
    if (style.objectFit !== 'contain' || style.objectPosition !== '50% 50%') return null;
    const bounds = reference.getBoundingClientRect(), videoBounds = video.getBoundingClientRect();
    if (!bounds.width || !bounds.height || ['left', 'top', 'width', 'height'].some(key => Math.abs(bounds[key] - videoBounds[key]) > 1)) return null;
    if (!canvas.hidden) {
        const draftBounds = canvas.getBoundingClientRect();
        if (['left', 'top', 'width', 'height'].some(key => Math.abs(bounds[key] - draftBounds[key]) > 1)) return null;
    }
    const mapper = createCoordinateMapper({canvasWidth: reference.clientWidth, canvasHeight: reference.clientHeight,
        videoWidth: video.videoWidth, videoHeight: video.videoHeight, perception: null});
    return {bounds, mirrorX, mapper, width: reference.clientWidth, height: reference.clientHeight,
        layoutKey: JSON.stringify([bounds.left, bounds.top, bounds.width, bounds.height, reference.clientWidth, reference.clientHeight,
            video.videoWidth, video.videoHeight, mirrorX])};
}

function* ancestors(node) { for (; node; node = node.parentElement) yield node; }
function pointer(event, geometry, port = state.port) {
    return pointerPosition(event.clientX, event.clientY, geometry.bounds, geometry.width, geometry.height,
        video.videoWidth, video.videoHeight, port.source, geometry.mirrorX);
}

function regionsFor(geometry) {
    return editableRegions(getDisplayedFrameIndex(), models, pipeline, roiInputsAvailable()).map(({port, region}) => {
        const key = targetKey(port.target);
        const rect = key === targetKey(state.target) && state.pixels ? state.pixels : region;
        return {key, port, rect, box: geometry.mapper.rect({...rect, frameWidth: port.source.width, frameHeight: port.source.height})};
    });
}

function regionSignature(regions) {
    return JSON.stringify(regions.map(({key, port, rect}) => [key, port.configurationId,
        port.outputIdentity.producerId, port.outputIdentity.inferId, port.source.width, port.source.height,
        ...ROI_FIELDS.map(field => rect[field])]).sort((a, b) => a[0].localeCompare(b[0])));
}

function regionsAt(event, geometry, regions) {
    return regions.filter(region => {
        const point = pointer(event, geometry, region.port);
        return point?.inside && hitRegion(point, region.box) !== 'outside';
    });
}

function selectRoi(region) {
    if (!editToggle.checked) return false;
    const path = JSON.stringify(region.port.target.elementPath);
    const summary = [...document.querySelectorAll('.model-roi-summary')].find(node => node.dataset.roiTarget === path);
    if (!summary?.isConnected) return false;
    const nextHost = summary.parentElement;
    nextHost.open = true;
    openEditor({host: nextHost, target: region.port.target, label: roiStageLabel(region.port.outputIdentity)});
    if (!state.known && !state.pending && state.canRead) void request('get');
    return host === nextHost;
}

function hidePicker() {
    const previous = pickerSnapshot;
    pickerSnapshot = null;
    if (picker.matches(':popover-open')) picker.hidePopover();
    if (previous) queueMicrotask(refreshIfIdle);
}

picker.addEventListener('toggle', () => {
    if (!picker.matches(':popover-open')) {
        pickerSnapshot = null;
        refreshIfIdle();
    }
});

// Automatic popover dismissal can consume the pointer-up that opens a captured-pointer menu.
document.addEventListener('pointerdown', event => {
    if (picker.matches(':popover-open') && !picker.contains(event.target)) hidePicker();
});

function showPicker(event, geometry, regions) {
    const choices = regionsAt(event, geometry, regions);
    if (!choices.length) return;
    hidePicker();
    const signature = regionSignature(regions), layoutKey = geometry.layoutKey;
    pickerSnapshot = {signature, layoutKey};
    picker.replaceChildren();
    for (const [index, region] of choices.entries()) {
        const button = document.createElement('button');
        button.type = 'button';
        button.setAttribute('role', 'menuitem');
        button.tabIndex = index === 0 ? 0 : -1;
        button.title = JSON.stringify(region.port.target.elementPath);
        button.style.setProperty('--roi-color', roiColor(region.port.outputIdentity));
        const swatch = document.createElement('span');
        swatch.className = 'roi-swatch';
        swatch.setAttribute('aria-hidden', 'true');
        const label = document.createElement('span');
        label.textContent = roiStageLabel(region.port.outputIdentity);
        button.append(swatch, label);
        button.addEventListener('click', () => {
            const currentGeometry = pointerGeometry();
            const current = currentGeometry ? regionsFor(currentGeometry) : [];
            hidePicker();
            if (currentGeometry?.layoutKey !== layoutKey || regionSignature(current) !== signature) return;
            const selected = current.find(item => item.key === region.key);
            if (selected && selectRoi(selected)) {
                pointerTarget = selected.key; // Keep the chosen ROI selected across moves and resizes.
                host.querySelector('summary').focus({preventScroll: true});
            }
        });
        picker.append(button);
    }
    picker.style.left = picker.style.top = '0px';
    picker.showPopover();
    const bounds = picker.getBoundingClientRect(), gap = parseFloat(getComputedStyle(picker).paddingLeft);
    picker.style.left = `${Math.max(gap, Math.min(event.clientX, window.innerWidth - bounds.width - gap))}px`;
    picker.style.top = `${Math.max(gap, Math.min(event.clientY, window.innerHeight - bounds.height - gap))}px`;
    picker.querySelector('button').focus();
}

picker.addEventListener('keydown', event => {
    const buttons = [...picker.querySelectorAll('button')];
    if (['ArrowDown', 'ArrowUp', 'Home', 'End'].includes(event.key)) {
        event.preventDefault();
        const index = buttons.indexOf(document.activeElement);
        const next = event.key === 'Home' ? 0 : event.key === 'End' ? buttons.length - 1
            : (index + (event.key === 'ArrowDown' ? 1 : -1) + buttons.length) % buttons.length;
        buttons.forEach((button, at) => { button.tabIndex = at === next ? 0 : -1; });
        buttons[next]?.focus();
    }
});

function updateGesture(event, geometry) {
    const end = pointer(event, geometry);
    if (!end) { cancelGesture(); return; }
    const rect = dragRegion(gesture.mode, gesture.start, end, gesture.base, state.port.source);
    if (roiKey({...rect, units: 'pixels'}) === roiKey({...state.pixels, units: 'pixels'})) return;
    state.edit({...rect, units: 'pixels'});
    queued = false; error = '';
    writeFields(); updateUi();
}

function armPendingGesture() {
    if (pendingPointer?.kind !== 'drag' || !state.editable) return;
    const waiting = pendingPointer;
    const geometry = pointerGeometry();
    const region = geometry && regionsFor(geometry).find(item => item.key === waiting.key);
    if (!region || state.revision !== waiting.revision || geometry.layoutKey !== waiting.layoutKey || !state.pixels) {
        cancelGesture(false); return;
    }
    const start = pointer(waiting.start, geometry);
    const mode = start?.inside ? hitRegion(start, region.box) : 'outside';
    if (mode === 'outside') { cancelGesture(false); return; }
    pendingPointer = null;
    gesture = {pointerId: waiting.pointerId, start, base: state.pixels,
        mode, before: structuredClone(state.draft),
         revision: state.revision, layoutKey: geometry.layoutKey};
    updateGesture(waiting.last, geometry);
}

canvas.addEventListener('pointerdown', event => {
    if (event.button !== 0 || event.isPrimary === false || gesture || pendingPointer) return;
    const geometry = pointerGeometry();
    if (!geometry) return;
    const regions = regionsFor(geometry), hits = regionsAt(event, geometry, regions);
    if (!hits.length) { pointerTarget = null; return; }
    event.preventDefault();
    const selected = hits.length === 1 ? hits[0] : hits.find(item => item.key === pointerTarget);
    const start = {clientX: event.clientX, clientY: event.clientY};
    if (!selected) {
        pendingPointer = {kind: 'choose', pointerId: event.pointerId, start,
            signature: regionSignature(regions), layoutKey: geometry.layoutKey};
    } else {
        hidePicker();
        if (!selectRoi(selected)) return;
        if (state.known && Object.keys(state.errors).length) { state.restore(); writeFields(); updateUi(); }
        pendingPointer = {kind: 'drag', pointerId: event.pointerId, start, last: start, key: selected.key,
            revision: state.revision, layoutKey: geometry.layoutKey};
        pointerTarget = selected.key;
    }
    canvas.setPointerCapture(event.pointerId);
    armPendingGesture();
});
canvas.addEventListener('pointermove', event => {
    const geometry = pointerGeometry();
    if (pendingPointer) {
        if (pendingPointer.pointerId === event.pointerId) pendingPointer.last = {clientX: event.clientX, clientY: event.clientY};
        return;
    }
    if (!gesture) {
        const hits = geometry ? regionsAt(event, geometry, regionsFor(geometry)) : [];
        const selected = hits.length === 1 ? hits[0] : hits.find(item => item.key === pointerTarget);
        hoverMode = selected ? hitRegion(pointer(event, geometry, selected.port), selected.box) : hits.length ? 'choose' : 'outside';
        return;
    }
    if (gesture.pointerId !== event.pointerId) return;
    if (!geometry || gesture.revision !== state.revision || gesture.layoutKey !== geometry.layoutKey) { cancelGesture(); return; }
    updateGesture(event, geometry);
});
canvas.addEventListener('pointerup', event => {
    if (pendingPointer?.pointerId === event.pointerId) {
        const waiting = pendingPointer, geometry = pointerGeometry();
        cancelGesture(false);
        const regions = geometry ? regionsFor(geometry) : [];
        if (waiting.kind === 'choose' && geometry?.layoutKey === waiting.layoutKey && regionSignature(regions) === waiting.signature)
            showPicker(waiting.start, geometry, regions);
        return;
    }
    if (!gesture || gesture.pointerId !== event.pointerId) return;
    const geometry = pointerGeometry();
    if (!geometry || gesture.revision !== state.revision || geometry.layoutKey !== gesture.layoutKey
        || !regionsFor(geometry).some(region => region.key === targetKey(state.target))) { cancelGesture(); return; }
    cancelGesture(false);
    commit();
});
for (const type of ['pointercancel', 'lostpointercapture']) canvas.addEventListener(type, event => {
    if (gesture && event.pointerId === gesture.pointerId || pendingPointer && event.pointerId === pendingPointer.pointerId) cancelGesture();
});
canvas.addEventListener('contextmenu', event => {
    const geometry = pointerGeometry();
    if (!geometry) return;
    event.preventDefault(); cancelGesture();
    showPicker(event, geometry, regionsFor(geometry));
});

function drawEditor() {
    animationFrame = null;
    if (canvas.hidden !== !editToggle.checked) canvas.hidden = !editToggle.checked;
    if (!editToggle.checked) {
        canvas.style.visibility = 'hidden';
        canvas.style.pointerEvents = 'none';
        setInferenceRegionEditing(null);
        return;
    }
    const geometry = pointerGeometry(), regions = geometry ? regionsFor(geometry) : [];
    const visible = Boolean(geometry && regions.length);
    if (gesture && (!visible || geometry.layoutKey !== gesture.layoutKey
        || !regions.some(region => region.key === targetKey(state.target)))) cancelGesture();
    if (pendingPointer && (!visible || geometry.layoutKey !== pendingPointer.layoutKey)) cancelGesture(false);
    if (pickerSnapshot && (!visible || geometry.layoutKey !== pickerSnapshot.layoutKey
        || regionSignature(regions) !== pickerSnapshot.signature)) hidePicker();
    canvas.style.visibility = visible ? 'visible' : 'hidden';
    canvas.style.pointerEvents = visible ? 'auto' : 'none';
    const selected = regions.find(region => region.key === targetKey(state.target) && state.pixels && host?.open);
    setInferenceRegionEditing(selected ? selected.port.outputIdentity : null);
    if (visible) {
        const mode = gesture?.mode || hoverMode;
        canvas.style.cursor = ['nw', 'se'].includes(mode) ? geometry?.mirrorX ? 'nesw-resize' : 'nwse-resize'
            : ['ne', 'sw'].includes(mode) ? geometry?.mirrorX ? 'nwse-resize' : 'nesw-resize'
                : ['n', 's'].includes(mode) ? 'ns-resize' : ['e', 'w'].includes(mode) ? 'ew-resize'
                    : mode === 'move' ? 'move' : mode === 'choose' ? 'pointer' : 'default';
        const dpr = window.devicePixelRatio || 1;
        const width = Math.max(1, Math.round(canvas.clientWidth * dpr)), height = Math.max(1, Math.round(canvas.clientHeight * dpr));
        if (canvas.width !== width || canvas.height !== height) { canvas.width = width; canvas.height = height; }
        const ctx = canvas.getContext('2d');
        ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
        ctx.clearRect(0, 0, canvas.clientWidth, canvas.clientHeight);
        for (const region of regions) {
            const {box} = region;
            const display = geometry.mapper.display;
            ctx.save(); ctx.beginPath(); ctx.rect(display.x, display.y, display.width, display.height); ctx.clip();
            if (region === selected) {
                ctx.strokeStyle = '#000000'; ctx.lineWidth = 4; ctx.strokeRect(box.x, box.y, box.width, box.height);
                const color = roiColor(region.port.outputIdentity);
                ctx.strokeStyle = color; ctx.lineWidth = 2; ctx.strokeRect(box.x, box.y, box.width, box.height);
                const kind = state.dirty || state.pending ? 'Updating ROI' : state.draft === null ? 'Full frame' : 'ROI';
                drawTextChip(ctx, `${roiStageLabel(region.port.outputIdentity)} · ${kind}`, box.x + 8, box.y + 8, 13, color);
            }
            for (const handle of regionHandles(box)) {
                ctx.fillStyle = '#ffffff'; ctx.fillRect(handle.x - 4, handle.y - 4, 8, 8);
                ctx.strokeStyle = '#000000'; ctx.lineWidth = 1; ctx.strokeRect(handle.x - 4, handle.y - 4, 8, 8);
            }
            ctx.restore();
        }
    }
    animationFrame = window.requestAnimationFrame(drawEditor);
}
drawEditor();
