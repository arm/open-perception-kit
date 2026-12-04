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

function isFollowingTail(log) {
    const height = log.clientHeight;
    return height > 0 && log.scrollHeight - height - log.scrollTop <= TAIL_THRESHOLD_PX;
}

function applyRowVisibility(row) {
    const {source, severity, stageId} = row.dataset;
    row.hidden = excludedSources.has(source) || excludedSeverities.has(severity) ||
        (selectedStageId !== '' && !excludedSources.has('OPK runtime') && stageId !== selectedStageId);
}

function appendLogLine(container, {source, severity, message, timestampMs, stageId}) {
    const line = document.createElement('div');
    line.className = 'log-line';
    line.dataset.source = source;
    line.dataset.severity = severity;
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
        if (followTail && !row.hidden) logEl.scrollTop = logEl.scrollHeight;
        updateCopyButtonState();
    }
    console[type === 'error' ? 'error' : 'log']('[WebRTC UI]', message);
}

export function appendRuntimeLogs({reset, records, droppedRecords}) {
    if (!logEl || !Array.isArray(records)) return;

    const followTail = isFollowingTail(logEl);
    if (reset) {
        for (const row of runtimeRows.splice(0)) row.remove();
    }
    const rows = document.createDocumentFragment();
    const source = 'OPK runtime';
    if (Number.isSafeInteger(droppedRecords) && droppedRecords > 0) {
        const noun = droppedRecords === 1 ? 'record' : 'records';
        runtimeRows.push(appendLogLine(rows, {source, severity: 'Warn',
            message: `Skipped ${droppedRecords} runtime log ${noun}`, timestampMs: Date.now()}));
    }
    for (const record of records.slice(-MAX_RUNTIME_ROWS)) {
        if (!record || typeof record.timestampMs !== 'number' ||
            typeof record.message !== 'string' ||
            !['Error', 'Warn', 'Notice', 'Info', 'Debug'].includes(record.severity)) continue;
        const {severity, timestampMs, message} = record;
        if (!Number.isFinite(new Date(timestampMs).getTime())) continue;
        const stageId = typeof record.stageId === 'string' ? record.stageId : undefined;
        runtimeRows.push(appendLogLine(rows, {source, severity, timestampMs, message, stageId}));
    }
    for (const row of runtimeRows.splice(0, Math.max(0, runtimeRows.length - MAX_RUNTIME_ROWS))) {
        row.remove();
    }
    const scrollToTail = followTail && rows.querySelector('.log-line:not([hidden])');
    logEl.append(rows);
    refreshStages();
    if (scrollToTail) logEl.scrollTop = logEl.scrollHeight;
    updateCopyButtonState();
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
copyButton?.addEventListener('click', copyLog);
updateCopyButtonState();
