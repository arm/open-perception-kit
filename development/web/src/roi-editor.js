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
import {getDisplayedFrameIndex, getInferenceRegionPresentation, setInferenceRegionVisible} from './client-osd.js';
import {RoiEditorState, displayedRegion} from './roi-editor-state.js';
import {ROI_FIELDS, roiPixels, pixelsToRoi, pointerPosition, dragRegion, hitRegion, regionHandles} from './roi-geometry.js';
import {createCoordinateMapper, drawTextChip} from './overlay-drawing.js';
import {validTarget} from './pipeline-input-client.js';

const element = id => document.getElementById(id);
const panel = element('roiEditor'), canvas = element('roiDraftCanvas'), video = element('video');
const state = new RoiEditorState();
const fields = Object.fromEntries(ROI_FIELDS.map(key => [key, element(`roi${key[0].toUpperCase()}${key.slice(1)}`)]));
let models = [], pipeline = null, opener = null, ticket = null, attemptedRevision = -1, gesture = null;
let message = '', error = '';
let hoverMode = 'draw';
let discardedDraft = false;

function text(node, value) { if (node.textContent !== value) node.textContent = value; }

function writeFields() {
    element('roiUnits').value = state.units;
    const value = state.draft === null ? state.units === 'normalized' ? {x: 0, y: 0, width: 1, height: 1}
        : state.port?.source?.available ? roiPixels(null, state.port.source) : null : state.draft;
    for (const key of ROI_FIELDS) fields[key].value = value?.[key] ?? '';
}

function showVisibility() {
    if (!state.target) return;
    const presentation = getInferenceRegionPresentation(state.port?.outputIdentity);
    element('roiShow').disabled = !presentation;
    element('roiShow').checked = presentation?.enabled || false;
}

function updateUi() {
    if (!state.target) return;
    element('roiFields').disabled = !state.editable;
    element('roiApply').disabled = !state.canApply;
    element('roiRead').disabled = !state.canRead || state.pending;
    const source = state.port?.source;
    text(element('roiSource'), source?.available ? `Source: ${source.width} × ${source.height} pixels` : 'Source dimensions unavailable');
    const errors = state.dirty ? state.errors : {};
    for (const key of ROI_FIELDS) {
        const detail = errors[key] || '';
        fields[key].setCustomValidity(detail);
        fields[key].setAttribute('aria-invalid', String(Boolean(detail)));
        fields[key].step = state.units === 'pixels' ? '1' : 'any';
        fields[key].min = '0';
        fields[key].max = state.units === 'pixels' ? source?.[key === 'x' || key === 'width' ? 'width' : 'height'] ?? '' : '1';
        text(element(`${fields[key].id}Error`), detail);
    }
    text(element('roiStatus'), state.pending ? 'Waiting for runtime readback…'
        : state.reason || (!state.known ? 'Read current state before editing.' : message));
    text(element('roiReportNotice'), state.reportDiffers
        ? 'The latest runtime report differs from the last read/acknowledgement. Your draft is unchanged. Read current to reconcile.' : '');
    text(element('roiError'), error);
    element('roiError').hidden = !error;
    showVisibility();
}

function cancelGesture(restore = true) {
    if (!gesture) return;
    const previous = gesture;
    gesture = null;
    if (canvas.hasPointerCapture(previous.pointerId)) canvas.releasePointerCapture(previous.pointerId);
    if (restore) { state.draft = previous.before; state.dirty = previous.dirty; writeFields(); updateUi(); }
}

function abandonRequest() {
    const previous = ticket;
    ticket = null;
    previous?.controller.abort();
}

function observe() {
    if (!state.target) return;
    const hadDraft = state.dirty || Boolean(gesture);
    if (state.observe(models, pipeline, roiInputsAvailable())) {
        discardedDraft ||= hadDraft;
        cancelGesture(false);
        abandonRequest();
        message = 'Stage or source changed; the old draft was discarded.';
        error = '';
        writeFields();
    }
    updateUi();
    if (state.canRead && !state.known && !ticket && attemptedRevision !== state.revision) void request('get');
}

async function request(operation) {
    if (!state.canRead || state.pending || operation === 'set' && !state.canApply) return;
    cancelGesture(operation !== 'set');
    const input = state.request(operation);
    const current = {controller: new AbortController(), revision: state.revision};
    ticket = current;
    attemptedRevision = state.revision;
    state.pending = true;
    error = '';
    updateUi();
    try {
        const result = await requestPipelineInput(input, {signal: current.controller.signal});
        if (ticket !== current || !state.target) return;
        if (!state.accept(result, current.revision)) {
            state.invalidate();
            attemptedRevision = state.revision;
            writeFields();
            throw new Error('Source changed during readback. Wait for fresh state, then Read current.');
        }
        writeFields();
        message = operation === 'set'
            ? 'Configuration accepted. Only matched video metadata shows the effective ROI; acceptance does not mean inference executed.'
            : `${discardedDraft ? 'Stage or source changed; previous draft discarded. ' : ''}Runtime configuration read. Edit the draft, then Apply.`;
        discardedDraft = false;
    } catch (failure) {
        if (ticket !== current || !state.target) return;
        error = `${failure.outcomeUnknown ? 'Outcome unknown. ' : ''}${failure.message}`;
        if (failure.outcomeUnknown || operation === 'get') state.known = false;
        if (['source-mismatch', 'stale-configuration', 'target-unavailable'].includes(failure.code)) {
            state.invalidate();
            attemptedRevision = state.revision;
            writeFields();
        }
    } finally {
        if (ticket === current) { ticket = null; state.pending = false; updateUi(); }
    }
}

function close() {
    const target = JSON.stringify(state.target?.elementPath);
    cancelGesture(false);
    abandonRequest();
    state.close();
    discardedDraft = false;
    panel.hidden = true;
    window.dispatchEvent(new Event('roi-editor-visibility-change'));
    canvas.hidden = true;
    canvas.width = canvas.height = 1;
    const fallback = [...document.querySelectorAll('[data-roi-target]')].find(button => button.dataset.roiTarget === target);
    const focus = opener?.isConnected && !opener.disabled ? opener : fallback && !fallback.disabled ? fallback : element('clientOsdControlsBtn');
    focus?.focus();
}

window.addEventListener('roi-editor-open', event => {
    if (!validTarget(event.detail?.target)) return;
    cancelGesture(false);
    abandonRequest();
    state.open(event.detail.target);
    discardedDraft = false;
    opener = event.detail.opener;
    error = ''; message = '';
    text(element('roiTarget'), `${event.detail.label} · ${JSON.stringify(state.target.elementPath)}`);
    panel.hidden = false;
    window.dispatchEvent(new Event('roi-editor-visibility-change'));
    canvas.hidden = false;
    canvas.style.visibility = 'hidden';
    canvas.style.pointerEvents = 'none';
    panel.scrollIntoView({block: 'nearest'});
    observe();
    element('roiCancel').focus();
});
window.addEventListener('pipeline-state-change', event => {
    pipeline = event.detail;
    if (!pipeline) observe(); // Non-null reports dispatch models-change immediately afterwards.
});
window.addEventListener('models-change', event => { models = event.detail || []; observe(); });
window.addEventListener('pipeline-stopped', () => {
    if (!state.target) return;
    discardedDraft ||= state.dirty || Boolean(gesture);
    state.invalidate(); cancelGesture(false); abandonRequest(); writeFields(); updateUi();
});
window.addEventListener('overlay-preferences-change', showVisibility);
element('roiCancel').addEventListener('click', close);
document.addEventListener('keydown', event => {
    if (event.key === 'Escape' && !event.defaultPrevented && !event.isComposing && !panel.hidden && !document.querySelector('dialog[open]')) {
        event.preventDefault(); close();
    }
});
element('roiForm').addEventListener('submit', event => {
    event.preventDefault();
    if (!state.canApply) { updateUi(); Object.keys(state.errors).map(key => fields[key])[0]?.focus(); return; }
    void request('set');
});
element('roiRead').addEventListener('click', () => { cancelGesture(); void request('get'); });
for (const field of Object.values(fields)) field.addEventListener('input', () => {
    cancelGesture(false);
    state.draft = {...Object.fromEntries(ROI_FIELDS.map(key => [key, fields[key].valueAsNumber])),
        ...(state.units === 'pixels' ? {units: 'pixels'} : {})};
    state.dirty = true;
    error = ''; message = 'Draft changed; Apply to commit.';
    updateUi();
});
element('roiUnits').addEventListener('change', () => {
    if (!state.editable) return;
    cancelGesture(false);
    const units = element('roiUnits').value;
    const pixels = roiPixels(state.draft, state.port.source);
    if (!pixels) {
        element('roiUnits').value = state.units;
        error = 'Correct the rectangle before changing units.';
    } else {
        state.units = units;
        if (state.draft !== null) state.draft = pixelsToRoi(pixels, units, state.port.source);
        state.dirty = true;
        writeFields();
        error = ''; message = 'Draft units changed; normalized endpoints round to source pixels.';
    }
    updateUi();
});
element('roiFullFrame').addEventListener('click', () => {
    if (!state.editable) return;
    cancelGesture(false); state.draft = null; state.dirty = true;
    error = ''; message = 'Full frame is a draft. Apply to commit the reset.';
    writeFields(); updateUi();
});
element('roiDrawNew').addEventListener('click', () => {
    if (!state.editable) return;
    cancelGesture(false); state.draft = undefined; state.dirty = true;
    error = ''; message = 'Drag within the image to draw a new region, or enter coordinates.';
    writeFields(); updateUi();
});
element('roiShow').addEventListener('change', () => {
    setInferenceRegionVisible(state.port?.outputIdentity, element('roiShow').checked);
    showVisibility();
});

// Support the native contain layout and horizontal reflection of the common video/OSD parent.
// Video-only transforms, rotation, skew and independent CSS transforms fail closed for pointer use.
function pointerGeometry() {
    if (!state.editable || !displayedRegion(getDisplayedFrameIndex(), state.port)
        || document.body.classList.contains('video-feed-hidden') || document.body.classList.contains('sidebar-hidden')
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
function pointer(event, geometry) {
    return pointerPosition(event.clientX, event.clientY, geometry.bounds, geometry.width, geometry.height,
        video.videoWidth, video.videoHeight, state.port.source, geometry.mirrorX);
}
function draftBox(geometry) {
    const pixels = roiPixels(state.draft, state.port.source);
    return pixels && geometry.mapper.rect({...pixels, frameWidth: state.port.source.width, frameHeight: state.port.source.height});
}

canvas.addEventListener('pointerdown', event => {
    if (event.button !== 0 || event.isPrimary === false || gesture) return;
    const geometry = pointerGeometry();
    if (!geometry) return;
    const start = pointer(event, geometry);
    if (!start?.inside) return;
    event.preventDefault();
    gesture = {pointerId: event.pointerId, start, base: roiPixels(state.draft, state.port.source),
        mode: hitRegion(start, draftBox(geometry)), before: structuredClone(state.draft), dirty: state.dirty,
        revision: state.revision, layoutKey: geometry.layoutKey};
    canvas.setPointerCapture(event.pointerId);
});
canvas.addEventListener('pointermove', event => {
    const geometry = pointerGeometry();
    if (!gesture) {
        const point = geometry && pointer(event, geometry);
        hoverMode = point?.inside ? hitRegion(point, draftBox(geometry)) : 'outside';
        return;
    }
    if (gesture.pointerId !== event.pointerId) return;
    if (!geometry || gesture.revision !== state.revision || gesture.layoutKey !== geometry.layoutKey) { cancelGesture(); return; }
    const end = pointer(event, geometry);
    if (!end) { cancelGesture(); return; }
    const rect = dragRegion(gesture.mode, gesture.start, end, gesture.base, state.port.source);
    state.draft = pixelsToRoi(rect, state.units, state.port.source);
    state.dirty = true; error = ''; message = 'Draft changed; Apply to commit.';
    writeFields(); updateUi();
});
canvas.addEventListener('pointerup', event => {
    if (!gesture || gesture.pointerId !== event.pointerId) return;
    const geometry = pointerGeometry();
    if (!geometry || geometry.layoutKey !== gesture.layoutKey) { cancelGesture(); return; }
    cancelGesture(false);
});
canvas.addEventListener('pointercancel', () => cancelGesture());
canvas.addEventListener('lostpointercapture', () => cancelGesture());

function drawDraft() {
    if (!panel.hidden) {
        const geometry = pointerGeometry();
        if (gesture && (!geometry || geometry.layoutKey !== gesture.layoutKey)) cancelGesture();
        canvas.style.visibility = geometry ? 'visible' : 'hidden';
        canvas.style.pointerEvents = geometry ? 'auto' : 'none';
        const mode = gesture?.mode || hoverMode;
        canvas.style.cursor = ['nw', 'se'].includes(mode) ? geometry?.mirrorX ? 'nesw-resize' : 'nwse-resize'
            : ['ne', 'sw'].includes(mode) ? geometry?.mirrorX ? 'nwse-resize' : 'nesw-resize'
                : ['n', 's'].includes(mode) ? 'ns-resize' : ['e', 'w'].includes(mode) ? 'ew-resize'
                    : mode === 'move' ? 'move' : mode === 'outside' ? 'default' : 'crosshair';
        element('roiDrawNew').disabled = !geometry;
        text(element('roiPointerHint'), geometry ? 'Drag to draw, move the interior, or resize a handle. Numeric fields are the keyboard equivalent.'
            : 'Mouse editing needs matching, unambiguous video metadata and a visible contain layout. Video-only transforms, rotation and skew are unsupported.');
        if (geometry) {
            const dpr = window.devicePixelRatio || 1;
            const width = Math.max(1, Math.round(canvas.clientWidth * dpr)), height = Math.max(1, Math.round(canvas.clientHeight * dpr));
            if (canvas.width !== width || canvas.height !== height) { canvas.width = width; canvas.height = height; }
            const ctx = canvas.getContext('2d');
            ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
            ctx.clearRect(0, 0, canvas.clientWidth, canvas.clientHeight);
            const box = draftBox(geometry);
            if (box) {
                const display = geometry.mapper.display;
                ctx.save(); ctx.beginPath(); ctx.rect(display.x, display.y, display.width, display.height); ctx.clip();
                ctx.setLineDash([6, 4]); ctx.strokeStyle = '#000000'; ctx.lineWidth = 4; ctx.strokeRect(box.x, box.y, box.width, box.height);
                ctx.strokeStyle = '#ffffff'; ctx.lineWidth = 2; ctx.strokeRect(box.x, box.y, box.width, box.height);
                ctx.setLineDash([]);
                for (const handle of regionHandles(box)) {
                    ctx.fillStyle = '#ffffff'; ctx.fillRect(handle.x - 4, handle.y - 4, 8, 8);
                    ctx.strokeStyle = '#000000'; ctx.lineWidth = 1; ctx.strokeRect(handle.x - 4, handle.y - 4, 8, 8);
                }
                drawTextChip(ctx, state.draft === null ? 'Draft: Full frame' : 'Draft ROI', box.x + 8, box.y + 8, 13);
                ctx.restore();
            }
        }
    }
    window.requestAnimationFrame(drawDraft);
}
window.requestAnimationFrame(drawDraft);
