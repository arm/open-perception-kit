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

import {setPipelineState} from "./video-controls.js"
import {enableAudioButton} from "./audio.js"
import {enableMicrophoneButton} from "./microphone.js"
import {modelsManager} from "./models.js"
import {PipelineInputClient, INPUT_VERSION} from './pipeline-input-client.js';

import {encodeControlText, parseControlMessage, sendConnected} from './control-messages.js';

const CTRL_PROTO = location.protocol === 'https:' ? 'wss' : 'ws';
const CTRL_HOST = location.hostname;

const CTRL_PORT = (window.OPK_CONFIG && window.OPK_CONFIG.ctrlPort) ||
                (location.port || (location.protocol === 'https:' ? 443 : 80));

const CTRL_URL = `${CTRL_PROTO}://${CTRL_HOST}:${CTRL_PORT}/ws`;
export const MODEL_EDIT_SESSION = 'model_edit_session';

let ctrl = null;
const inputClient = new PipelineInputClient();
export const requestPipelineInput = (request, options) => inputClient.request(request, options);
export const roiInputsAvailable = () => inputClient.available();

let ctrlReconnectDelay = 1000;
const CTRL_RECONNECT_DELAY_MAX = 15000;
const CTRL_BACKOFF_FACTOR = 1.1;

function connectCtrl(manual = false) {
    if (ctrl && (ctrl.readyState === WebSocket.OPEN ||
                      ctrl.readyState === WebSocket.CONNECTING)) {
        return;
    }

    if (manual) {
        ctrlReconnectDelay = 1000;
    }

    const socket = new WebSocket(CTRL_URL);
    ctrl = socket;
    inputClient.bind(socket);

    socket.onopen = () => {
        if (ctrl !== socket) return;
        ctrlReconnectDelay = 1000;
    };

    socket.onmessage = (event) => {
        if (ctrl !== socket) return;
        const message = parseControlMessage(event.data);
        if (!message) {
            return;
        }
        const {data} = message;
        if (message.kind === 'filter') {
            window.dispatchEvent(new CustomEvent('detection-filter-reply', {detail: data}));
            return;
        }
        if (message.kind === 'prompt') {
            modelsManager.promptPanels?.receive(data);
            return;
        }
        if (data.type === 'pipeline_input_result') {
            inputClient.receive(data, socket);
            return;
        }
        if (data.type === MODEL_EDIT_SESSION) {
            modelsManager.acceptEditSession(data);
            return;
        }
        if (data.type === 'control_error') {
            modelsManager.showControlError(data.error);
            return;
        }
        inputClient.supported = data.control?.pipelineInputVersion === INPUT_VERSION;
        if (data.pipeline_state && typeof data.pipeline_state === 'object') {
            enableAudioButton(data.pipeline_state.audio);
            enableMicrophoneButton(data.pipeline_state.microphone);
            setPipelineState(data.pipeline_state);
            window.dispatchEvent(new CustomEvent('pipeline-state-change', {detail: data.pipeline_state}));
        }
        if (Array.isArray(data.models)) {
            if (Array.isArray(data.prompt_targets)) {
                modelsManager.promptPanels?.inventory(data.prompt_targets, data.model_editor?.configurationId);
            }
            window.dispatchEvent(new CustomEvent('models-change', {detail: data.models}));
            modelsManager.render(data.models, data.model_editor, data.pipeline_state, data.control, data.inputFilterTargets);
        }
    };

    socket.onerror = () => { ; };

    socket.onclose = () => {
        if (ctrl !== socket) return;
        inputClient.disconnect(socket);
        modelsManager.promptPanels?.disconnect();
        setPipelineState(null);
        modelsManager.render(modelsManager.serverModels, modelsManager.editor, null);
        window.dispatchEvent(new CustomEvent('pipeline-state-change', {detail: null}));
        enableMicrophoneButton(false);
        setTimeout(() => {
            if (ctrl !== socket) return;
            ctrlReconnectDelay = Math.min(ctrlReconnectDelay * CTRL_BACKOFF_FACTOR, CTRL_RECONNECT_DELAY_MAX);
            connectCtrl();
        }, ctrlReconnectDelay);
    };
}

export function ctrlSend(obj) {
    const payload = encodeControlText(obj);

    if (ctrl && ctrl.readyState === WebSocket.OPEN) {
        ctrl.send(payload);
        return true;
    }

    connectCtrl();
    throw new Error('Control connection lost; reconnect before making changes');
}

export function ctrlSendPrompt(message) {
    return sendConnected(ctrl, message, WebSocket.OPEN);
}

export function ctrlIsOpen() {
    return !!ctrl && ctrl.readyState === WebSocket.OPEN;
}

connectCtrl();
