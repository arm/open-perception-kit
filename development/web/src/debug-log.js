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

import { copyTextWithFeedback, setCopyButtonAvailable } from './copy-utils.js?v=icon-copy-buttons-20260608';

const copyButton = document.getElementById('copyDebugLogBtn');
const logEl = document.getElementById('log');
const filterRegion = document.getElementById('debugLogFilterRegion');
const filterDisclosure = document.getElementById('toggleDebugLogFilters');
const stageMenu = document.getElementById('logInferenceStage');
const MAX_RUNTIME_ROWS = 1024;
const TAIL_THRESHOLD_PX = 24;
const runtimeRows = [];
const excludedSources = new Set();
const excludedSeverities = new Set();
const modelStageNames = new Map();
let stageLabels = new Map();
let selectedStageId = '';
let hasRuntimeFeed = false;
let holdReadingPosition = false;

function isNearTail(log) {
    const height = log.clientHeight;
    return height > 0 && log.scrollHeight - height - log.scrollTop <= TAIL_THRESHOLD_PX;
}

function isFollowingTail(log) {
    return !holdReadingPosition && isNearTail(log);
}

function captureReadingPosition(log) {
    const scrollTop = log.scrollTop;
    const followTail = isFollowingTail(log);
    if (followTail || !log.clientHeight) return {scrollTop, followTail};

    const top = log.getBoundingClientRect().top + log.clientTop;
    for (const row of log.children) {
        if (row.hidden) continue;
        const bounds = row.getBoundingClientRect();
        if (bounds.bottom <= top) continue;
        if (bounds.top >= top + log.clientHeight) break;
        return {scrollTop, followTail, anchor: row, offset: bounds.top - top};
    }
    return {scrollTop, followTail};
}

function restoreReadingPosition(log, {scrollTop, anchor, offset}) {
    let row = anchor;
    if (anchor?.dataset.source === 'OPK runtime') {
        const {sequence, timestampMs} = anchor.dataset;
        row = sequence === undefined ? undefined : runtimeRows.find(candidate =>
            candidate.dataset.sequence === sequence && candidate.dataset.timestampMs === timestampMs);
    }
    if (row && !row.hidden) {
        const top = log.getBoundingClientRect().top + log.clientTop;
        log.scrollTop += row.getBoundingClientRect().top - top - offset;
    } else {
        log.scrollTop = scrollTop;
    }
    // A replacement may clamp a reader to the bottom. Keep their reading mode in that case.
    holdReadingPosition = isNearTail(log);
}

function finishLogUpdate(followTail, hasVisibleRows) {
    if (!hasVisibleRows) return;
    if (followTail) logEl.scrollTop = logEl.scrollHeight;
    if (holdReadingPosition && logEl.clientHeight && !isNearTail(logEl)) holdReadingPosition = false;
}

function applyRowVisibility(row) {
    const {source, severity, stageId} = row.dataset;
    row.hidden = excludedSources.has(source) || excludedSeverities.has(severity) ||
        (selectedStageId !== '' && !excludedSources.has('OPK runtime') && stageId !== selectedStageId);
}

function appendLogLine(container, {source, severity, message, timestampMs, stageId, sequence}) {
    const line = document.createElement('div');
    line.className = 'log-line';
    line.dataset.source = source;
    line.dataset.severity = severity;
    if (sequence !== undefined) {
        line.dataset.sequence = sequence;
        line.dataset.timestampMs = timestampMs;
    }
    const timestamp = document.createElement('span');
    const time = new Date(timestampMs);
    timestamp.textContent = `[${source === 'WebRTC' ? time.toLocaleTimeString() : time.toISOString()}]`;
    const tag = document.createElement('span');
    tag.className = 'log-tag';
    const level = document.createElement('span');
    level.className = 'log-severity';
    level.textContent = severity === 'Warn' ? 'Warning' : severity;
    tag.append(source, ' · ', level);
    if (stageId) {
        line.dataset.stageId = stageId;
        const stage = document.createElement('span');
        stage.className = 'log-stage';
        stage.textContent = ` · ${stageLabels.get(stageId) || stageId}`;
        tag.append(stage);
    }
    line.append(timestamp, ' ', tag, ' ', message);
    applyRowVisibility(line);
    container.append(line);
    return line;
}

function refreshStages() {
    if (!stageMenu) return;

    const stages = new Map(modelStageNames);
    for (const row of runtimeRows) {
        const {stageId} = row.dataset;
        if (stageId && !stages.has(stageId)) stages.set(stageId, stageId);
    }
    if (selectedStageId && !stages.has(selectedStageId)) stages.set(selectedStageId, selectedStageId);

    const nameCounts = new Map();
    for (const name of stages.values()) {
        nameCounts.set(name, (nameCounts.get(name) || 0) + 1);
    }
    const labels = new Map(Array.from(stages, ([id, name]) =>
        [id, nameCounts.get(name) > 1 && name !== id ? `${name} (${id})` : name]));
    const current = Array.from(stageMenu.options).slice(1);
    if (current.length === labels.size &&
        current.every(option => labels.get(option.value) === option.text)) return;

    stageLabels = labels;
    stageMenu.replaceChildren(new Option('All stages', ''),
        ...Array.from(labels, ([id, label]) => new Option(label, id)));
    stageMenu.value = selectedStageId;
    for (const row of runtimeRows) {
        const {stageId} = row.dataset;
        if (stageId) row.querySelector('.log-stage').textContent = ` · ${labels.get(stageId)}`;
    }
}

function setModelStages(event) {
    modelStageNames.clear();
    for (const model of event.detail || []) {
        const id = model.stageId;
        if (typeof id !== 'string' || !id) continue;
        const displayName = typeof model.displayName === 'string' ? model.displayName.trim() : '';
        const name = typeof model.name === 'string' ? model.name.trim() : '';
        modelStageNames.set(id, displayName || name || id);
    }
    refreshStages();
}

export function appendWebRtcLog(message, type = 'info') {
    if (logEl) {
        const followTail = isFollowingTail(logEl);
        const severity = type === 'error' ? 'Error' : 'Info';
        const row = appendLogLine(logEl, {source: 'WebRTC', severity, message: String(message), timestampMs: Date.now()});
        finishLogUpdate(followTail, !row.hidden);
        updateCopyButtonState();
    }
    console[type === 'error' ? 'error' : 'log']('[WebRTC UI]', message);
}

function readRuntimeRows(records, droppedRecords) {
    const rows = [];
    if (Number.isSafeInteger(droppedRecords) && droppedRecords > 0) {
        const noun = droppedRecords === 1 ? 'record' : 'records';
        rows.push({severity: 'Warn',
            message: `Skipped ${droppedRecords} runtime log ${noun}`, timestampMs: Date.now()});
    }
    for (const record of records.slice(-MAX_RUNTIME_ROWS)) {
        if (!record || typeof record.timestampMs !== 'number' ||
            typeof record.message !== 'string' ||
            !['Error', 'Warn', 'Notice', 'Info', 'Debug'].includes(record.severity)) continue;
        const {severity, timestampMs, message} = record;
        if (!Number.isFinite(new Date(timestampMs).getTime())) continue;
        const stageId = typeof record.stageId === 'string' ? record.stageId : undefined;
        const sequence = typeof record.sequence === 'string' ? record.sequence : undefined;
        rows.push({severity, timestampMs, message, stageId, sequence});
    }
    return rows;
}

function updateRuntimeRows(records, reset, position) {
    const followTail = position?.followTail ?? isFollowingTail(logEl);
    if (reset) {
        for (const row of runtimeRows.splice(0)) row.remove();
    }
    const rows = document.createDocumentFragment();
    for (const record of records) {
        runtimeRows.push(appendLogLine(rows, {...record, source: 'OPK runtime'}));
    }
    for (const row of runtimeRows.splice(0, Math.max(0, runtimeRows.length - MAX_RUNTIME_ROWS))) {
        row.remove();
    }
    const hasVisibleRows = !!rows.querySelector('.log-line:not([hidden])');
    logEl.append(rows);
    refreshStages();
    if (position && !followTail) {
        restoreReadingPosition(logEl, position);
    } else {
        finishLogUpdate(followTail, hasVisibleRows);
    }
    updateCopyButtonState();
}

export function createRuntimeLogReceiver() {
    let replacement;
    return ({reset, records, droppedRecords, replayComplete}) => {
        if (!logEl || !Array.isArray(records)) return;
        if (reset) {
            replacement = hasRuntimeFeed ? [] : undefined;
            hasRuntimeFeed = true;
        }
        const rows = readRuntimeRows(records, droppedRecords);
        if (!replacement) {
            updateRuntimeRows(rows, reset);
            return;
        }
        replacement.splice(0, Math.max(0, replacement.length + rows.length - MAX_RUNTIME_ROWS));
        replacement.push(...rows.slice(-MAX_RUNTIME_ROWS));
        if (replayComplete === true) {
            updateRuntimeRows(replacement, true, captureReadingPosition(logEl));
            replacement = undefined;
        }
    };
}

async function copyLog() {
    const visible = logEl?.querySelectorAll('.log-line:not([hidden])') || [];
    const text = Array.from(visible, line => line.textContent.trim()).join('\n');
    await copyTextWithFeedback(copyButton, text, 'Copy');
}

function updateCopyButtonState() {
    setCopyButtonAvailable(copyButton, !!logEl?.querySelector('.log-line:not([hidden])'));
}

function applyFilters() {
    for (const row of logEl?.children || []) applyRowVisibility(row);
    updateCopyButtonState();
}

function bindFilterGroup(buttons, valueKey, exclusions, lastActiveHint) {
    for (const button of buttons) {
        button.addEventListener('click', () => {
            if (button.getAttribute('aria-disabled') === 'true') return;
            const value = button.dataset[valueKey];
            if (!exclusions.delete(value)) exclusions.add(value);
            for (const option of buttons) {
                const included = !exclusions.has(option.dataset[valueKey]);
                const lastActive = included && buttons.length - exclusions.size === 1;
                option.setAttribute('aria-pressed', String(included));
                option.setAttribute('aria-disabled', String(lastActive));
                option.title = lastActive ? lastActiveHint :
                    `${included ? 'Hide' : 'Show'} ${option.textContent} logs`;
            }
            stageMenu.disabled = excludedSources.has('OPK runtime');
            applyFilters();
        });
    }
}

bindFilterGroup(document.querySelectorAll('[data-log-severity]'), 'logSeverity',
    excludedSeverities, 'Keep at least one severity on');
bindFilterGroup(document.querySelectorAll('[data-log-source]'), 'logSource',
    excludedSources, 'Keep at least one log source on');
stageMenu?.addEventListener('change', () => {
    selectedStageId = stageMenu.value;
    refreshStages();
    applyFilters();
});
filterDisclosure?.addEventListener('click', () => {
    filterRegion.inert = !filterRegion.inert;
    const visible = !filterRegion.inert;
    filterDisclosure.setAttribute('aria-expanded', String(visible));
    filterDisclosure.setAttribute('aria-pressed', String(visible));
    filterDisclosure.title = visible ? 'Hide filters' : 'Show filters';
});
window.addEventListener('models-change', setModelStages);
const releaseReadingPosition = () => { holdReadingPosition = false; };
logEl?.addEventListener('wheel', releaseReadingPosition, {passive: true});
logEl?.addEventListener('touchmove', releaseReadingPosition, {passive: true});
logEl?.addEventListener('keydown', event => {
    if (['ArrowDown', 'ArrowUp', 'PageDown', 'PageUp', 'Home', 'End', ' '].includes(event.key)) {
        releaseReadingPosition();
    }
});
logEl?.addEventListener('scroll', () => {
    if (holdReadingPosition && logEl.clientHeight && !isNearTail(logEl)) releaseReadingPosition();
});
copyButton?.addEventListener('click', copyLog);
updateCopyButtonState();
