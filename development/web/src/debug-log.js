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
const MAX_RUNTIME_ROWS = 1024;
const runtimeRows = [];

function appendLogLine(container, source, severity, message, time) {
    const line = document.createElement('div');
    line.className = 'log-line' + (severity === 'Error' ? ' error' : '');
    const timestamp = document.createElement('span');
    timestamp.textContent = `[${time}]`;
    const tag = document.createElement('span');
    tag.className = 'log-tag';
    tag.textContent = `${source} · ${severity}`;
    line.append(timestamp, ' ', tag, ' ', message);
    container.append(line);
    return line;
}

export function appendWebRtcLog(message, type = 'info') {
    if (logEl) {
        const severity = type === 'error' ? 'Error' : 'Info';
        appendLogLine(logEl, 'WebRTC', severity, String(message), new Date().toLocaleTimeString());
        logEl.scrollTop = logEl.scrollHeight;
    }
    console[type === 'error' ? 'error' : 'log']('[WebRTC UI]', message);
}

export function appendRuntimeLogs({reset, records, droppedRecords}) {
    if (!logEl || !Array.isArray(records)) return;

    if (reset) {
        for (const row of runtimeRows.splice(0)) row.remove();
    }
    const rows = document.createDocumentFragment();
    if (Number.isSafeInteger(droppedRecords) && droppedRecords > 0) {
        const noun = droppedRecords === 1 ? 'record' : 'records';
        runtimeRows.push(appendLogLine(rows, 'OPK runtime', 'Warn',
            `Skipped ${droppedRecords} runtime log ${noun}`, new Date().toISOString()));
    }
    for (const record of records.slice(-MAX_RUNTIME_ROWS)) {
        if (!record || typeof record.timestampMs !== 'number' ||
            typeof record.message !== 'string' ||
            !['Error', 'Warn', 'Notice', 'Info', 'Debug'].includes(record.severity)) continue;
        const time = new Date(record.timestampMs);
        if (!Number.isFinite(time.getTime())) continue;
        runtimeRows.push(appendLogLine(rows, 'OPK runtime', record.severity,
            record.message, time.toISOString()));
    }
    for (const row of runtimeRows.splice(0, Math.max(0, runtimeRows.length - MAX_RUNTIME_ROWS))) {
        row.remove();
    }
    logEl.append(rows);
    logEl.scrollTop = logEl.scrollHeight;
}

function getLogText() {
    if (!logEl) return '';

    return Array.from(logEl.querySelectorAll('.log-line'))
        .map((line) => line.textContent.trim())
        .filter(Boolean)
        .join('\n');
}

async function copyLog() {
    if (!copyButton) return;

    const logText = getLogText();
    await copyTextWithFeedback(copyButton, logText, 'Copy');
}

function updateCopyButtonState() {
    setCopyButtonAvailable(copyButton, !!logEl?.querySelector('.log-line'));
}

copyButton?.addEventListener('click', copyLog);

if (logEl) {
    new MutationObserver(updateCopyButtonState).observe(logEl, {
        childList: true,
        subtree: true,
        characterData: true,
    });
}

updateCopyButtonState();
