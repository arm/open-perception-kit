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

import {createRuntimeLogReceiver} from './debug-log.js';

const port = window.OPK_CONFIG?.runtimeLogPort;
const protocol = location.protocol === 'https:' ? 'wss:' : 'ws:';
const subscription = JSON.stringify({type: 'subscribe_runtime_logs'});
const initialReconnectDelayMs = 1000;
const maxReconnectDelayMs = 15000;
let reconnectDelayMs = initialReconnectDelayMs;

function connect() {
    const socket = new WebSocket(`${protocol}//${location.hostname}:${port}/ws`);
    const receiveLogs = createRuntimeLogReceiver();
    socket.onopen = () => {
        reconnectDelayMs = initialReconnectDelayMs;
        socket.send(subscription);
    };
    socket.onmessage = (event) => {
        let data;
        try {
            data = JSON.parse(event.data);
        } catch {
            return;
        }
        if (data?.type === 'runtime_logs') {
            receiveLogs(data);
        }
    };
    socket.onclose = () => {
        socket.onmessage = null;
        window.setTimeout(connect, reconnectDelayMs);
        reconnectDelayMs = Math.min(reconnectDelayMs * 1.2, maxReconnectDelayMs);
    };
}

if (port) connect();
