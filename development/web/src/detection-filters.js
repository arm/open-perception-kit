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

import {ctrlSend} from './ctrlws.js';

const byId = id => document.getElementById(id);
const dialog = byId('filterPicker');
const memberSelect = byId('filterMember');
const script = byId('filterScript');
const scriptHint = byId('filterScriptHint');
const params = byId('filterParams');
const message = byId('filterMessage');
const setDetectionFilterButton = byId('setDetectionFilter');
const status = byId('filterStatus');
let target;
let pending = false;
let parametersReady = false;

function parameterField({name, kind, defaultLabel}) {
    const group = document.createElement('div');
    const label = document.createElement('label');
    const input = document.createElement(kind === 'boolean' ? 'select' : 'input');
    input.name = name;
    input.dataset.kind = kind;
    label.textContent = kind === 'json' ? `${name} (JSON value)` : name;
    if (kind === 'boolean') {
        input.add(new Option('True', 'true'));
        input.add(new Option('False', 'false'));
    } else if (kind === 'integer' || kind === 'number') {
        input.type = 'number';
        input.step = kind === 'integer' ? '1' : 'any';
    }
    input.required = kind !== 'string';
    label.appendChild(input);
    if (defaultLabel !== undefined) {
        const overrideLabel = document.createElement('label');
        const override = document.createElement('input');
        override.type = 'checkbox';
        input.disabled = true;
        override.addEventListener('change', () => { input.disabled = !override.checked; });
        overrideLabel.append(override, `Override default (${defaultLabel})`);
        group.append(label, overrideLabel);
    } else {
        group.appendChild(label);
    }
    return group;
}

function parameterValues() {
    const values = Object.create(null);
    for (const input of params.querySelectorAll('[data-kind]:enabled')) {
        const {kind} = input.dataset;
        if (kind === 'integer' || kind === 'number') {
            values[input.name] = input.valueAsNumber;
            if (kind === 'integer' && !Number.isSafeInteger(input.valueAsNumber))
                throw new Error(`Enter a safe integer for ${input.name}.`);
        } else if (kind === 'boolean') {
            values[input.name] = input.value === 'true';
        } else if (kind === 'json') {
            try {
                values[input.name] = JSON.parse(input.value, (_key, value) => {
                    if (typeof value === 'number' && Math.abs(value) > Number.MAX_SAFE_INTEGER)
                        throw new RangeError(`Numbers in ${input.name} must be within the safe integer range.`);
                    return value;
                });
            } catch (error) {
                if (error instanceof SyntaxError)
                    throw new Error(`Enter a valid JSON value for ${input.name}.`);
                throw error;
            }
        } else {
            values[input.name] = input.value;
        }
    }
    return values;
}

function setPending(value) {
    pending = value;
    byId('cancelFilter').disabled = value;
    memberSelect.disabled = value;
    script.disabled = value;
    params.inert = value;
    setDetectionFilterButton.disabled = value || !memberSelect.value || !parametersReady;
}

function request(command) {
    setPending(true);
    try {
        ctrlSend(command);
    } catch (error) {
        setPending(false);
        message.textContent = error.message;
    }
}

window.addEventListener('open-detection-filter', ({detail}) => {
    target = detail;
    byId('filterTitle').textContent = `Add input filter to ${target.element}`;
    memberSelect.replaceChildren(...target.memberIds.map(id => new Option(id, id)));
    byId('filterMemberField').hidden = target.memberIds.length === 1;
    const prompt = new Option('Select a script');
    prompt.disabled = true;
    script.replaceChildren(prompt, new Option('No filter', ''));
    script.selectedIndex = 0;
    scriptHint.hidden = true;
    parametersReady = false;
    params.replaceChildren();
    message.textContent = 'Loading scripts…';
    dialog.showModal();
    request({type: 'list_detection_filters'});
});

script.addEventListener('change', () => {
    params.replaceChildren();
    parametersReady = script.value === '';
    if (parametersReady) {
        message.textContent = '';
        setPending(false);
        return;
    }
    message.textContent = 'Reading script parameters…';
    request({type: 'describe_filter_parameters', script: script.value});
});

dialog.addEventListener('cancel', event => {
    if (pending) event.preventDefault();
});
byId('cancelFilter').addEventListener('click', () => { if (!pending) dialog.close(); });
byId('filterForm').addEventListener('submit', event => {
    event.preventDefault();
    if (pending || !parametersReady) return;
    try {
        const settings = parameterValues();
        message.textContent = script.value ? 'Loading filter…' : 'Disabling filter…';
        request({type: 'set_detection_filter', targetId: target.targetId, memberId: memberSelect.value,
                 script: script.value, params: settings});
    } catch (error) {
        message.textContent = error.message;
    }
});

window.addEventListener('detection-filter-reply', ({detail: reply}) => {
    setPending(false);
    if (reply.error) {
        message.textContent = reply.error;
        return;
    }
    if (reply.type === 'list_detection_filters') {
        scriptHint.textContent = `Save your .py filters in ${reply.scriptDirectory} on the system running OPK, then reopen Add filter.`;
        scriptHint.hidden = false;
        script.append(...reply.scripts.map(name => new Option(name, name)));
        message.textContent = reply.scripts.length ? '' : 'No installed filter scripts.';
    } else if (reply.type === 'describe_filter_parameters') {
        params.replaceChildren(...reply.parameters.map(parameterField));
        parametersReady = true;
        setDetectionFilterButton.disabled = false;
        message.textContent = reply.parameters.length ? '' : 'This script takes no parameters.';
    } else {
        const action = reply.script ? `Loaded ${reply.script}` : 'Disabled filter';
        status.textContent = `${action} on ${reply.element} (${reply.memberId}).`;
        dialog.close();
    }
});

window.addEventListener('pipeline-state-change', ({detail: state}) => {
    const canSetDetectionFilter = ['PLAYING', 'PAUSED'].includes(state?.state);
    if (!canSetDetectionFilter) {
        dialog.close();
        status.textContent = '';
    }
});
