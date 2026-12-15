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

const colors = new Map();
const palette = ['#ffcc00', '#00d4ff', '#ff6bcb', '#8bea77', '#ff9559', '#ad9bff'];

// Presentation only. Identity, not model name/order, keeps colors stable through
// card rebuilds, stage reordering and reconnects within this page session.
export function roiColor(identity) {
    const key = JSON.stringify([identity?.producerId || '', identity?.inferId || '']);
    if (!colors.has(key)) {
        const slot = colors.size;
        colors.set(key, palette[slot] || `hsl(${(slot * 137.508) % 360} 85% 65%)`);
    }
    return colors.get(key);
}

export function roiStageLabel(identity) {
    const producer = identity?.producerId, stage = identity?.inferId;
    return producer && stage && producer !== stage ? `${stage} (${producer})` : stage || producer || 'Inference stage';
}
