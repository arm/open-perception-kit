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

import './webrtc.js';
import {ctrlSendPrompt} from './ctrlws.js';
import {modelsManager} from './models.js';
import './detection-filters.js';
import './video-controls.js';
import './audio.js';
import './microphone.js';
import './output-panels.js';
import './layout-resize.js';
import './video-layout.js';
import './performance-metrics.js';
import './inference-output.js';
import './debug-log.js';
import './runtime-log-ws.js';
import './metadata-ws.js';
import './client-osd.js';
import {PromptPanels} from './prompt-panels.js';
import './roi-editor.js';

modelsManager.promptPanels = new PromptPanels(ctrlSendPrompt, () => modelsManager.repaint());
