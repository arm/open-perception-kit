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

import {PromptPanel} from './prompt-panel.js';
import {PromptSession} from './prompt-session.js';
import {matchingPromptResult, promptPoint, validPromptBox} from './prompt-inputs.js';
import {calculateContainedRect} from './overlay-drawing.js';

function showBox(surface, applied, box, area) {
    const selector = applied ? '.prompt-box.applied' : '.prompt-box.draft';
    let outline = surface.querySelector(selector);
    if (!validPromptBox(box)) {
        outline?.remove();
        return;
    }
    if (!outline) {
        outline = document.createElement('div');
        outline.className = applied ? 'prompt-box applied' : 'prompt-box draft';
        surface.append(outline);
    }
    Object.assign(outline.style, {
        left: `${area.x + box.left * area.width}px`, top: `${area.y + box.top * area.height}px`,
        width: `${(box.right - box.left) * area.width}px`,
        height: `${(box.bottom - box.top) * area.height}px`,
    });
}

export class PromptPanels {
    constructor(send, repaintCards) {
        this.session = new PromptSession(send);
        this.repaintCards = repaintCards;
        this.panels = new Map();
        this.generation = 0;
        this.video = document.getElementById('video');
        this.live = document.getElementById('prompt-live-surface');
        this.bindDrawing(this.live);
        this.observer = new ResizeObserver(() => this.refresh());
        this.observer.observe(this.live.parentElement);
        for (const type of ['resize', 'loadeddata', 'emptied']) {
            this.video.addEventListener(type, () => this.refresh());
        }
        window.addEventListener('feed-pause-change', () => this.refresh());
        window.addEventListener('video-layout-change', () => this.refresh());
        window.addEventListener('roi-editor-visibility-change', () => this.refresh());
        window.addEventListener('video-frame-results', ({detail}) => this.observe(detail));
        document.addEventListener('keydown', event => {
            if (event.key === 'Escape') {
                this.stopDrawing();
                this.refresh();
            }
        });
    }

    inventory(targets, configurationId) {
        this.configurationId = configurationId;
        this.session.updateTargets(targets);
        this.reconcile();
    }

    reconcile() {
        for (const [name, panel] of this.panels) {
            if (panel.stateOwner !== this.session.states.get(name)) {
                this.drop(panel);
            } else {
                const target = this.session.targets.find(candidate => candidate.target === name);
                if (JSON.stringify(panel.target) !== JSON.stringify(target)) {
                    panel.target = target;
                    panel.updateFormats();
                    panel.showDraft();
                }
            }
        }
        const signature = JSON.stringify([this.session.sessionId, this.configurationId, this.session.targets]);
        if (signature !== this.signature) {
            this.signature = signature;
            ++this.generation;
        }
    }

    receive(message) {
        if (message.type === 'prompt_capabilities') {
            if (this.session.capabilities(message)) {
                this.reconcile();
                this.repaintCards();
            }
        } else if (this.session.receive(message)) {
            this.refresh();
        }
    }

    disconnect() {
        this.session.disconnect();
        this.reconcile();
    }

    drop(panel) {
        if (this.drawing === panel) {
            this.stopDrawing();
        }
        if (this.focused === panel) {
            this.focused = null;
            this.live.hidden = true;
        }
        this.observer.unobserve(panel.sections.reference);
        this.panels.delete(panel.target.target);
        panel.node.remove();
    }

    mount(card, model, reason) {
        const targets = this.session.targets.filter(target => target.destination_element === model.element_name);
        if (!this.session.sessionId || !targets.length) {
            return;
        }
        // On ambiguity, keep an already owned revision reachable for explicit cancellation.
        const target = targets.length === 1 ? targets[0] : targets.find(candidate => {
            const owner = this.session.states.get(candidate.target);
            return owner?.active || owner?.pending;
        });
        if (!target) {
            const warning = document.createElement('p');
            warning.className = 'prompt-panel wfr-txt-caption';
            warning.textContent = 'Model Prompting unavailable. Multiple prompt routes target this model.';
            card.append(warning);
            return;
        }
        let panel = this.panels.get(target.target);
        if (!panel) {
            panel = new PromptPanel(target, this);
            panel.stateOwner = panel.state;
            this.panels.set(target.target, panel);
            this.bindDrawing(panel.sections.reference);
            this.observer.observe(panel.sections.reference);
        }
        panel.node.querySelector('summary').setAttribute('aria-label', `Model Prompting for ${model.displayName || model.name} (${model.element_name})`);
        panel.blocked = reason || (!model.active && 'Activate this model to use prompts.');
        card.append(panel.node);
        panel.render();
    }

    refresh() {
        if (this.drawing && (this.drawing.blocked || !this.drawing.node.open || !this.drawing.node.isConnected
            || (this.drawing.mode === 'BPRM' && !this.liveAvailable()))) {
            this.stopDrawing();
        }
        for (const panel of this.panels.values()) {
            panel.render();
        }
    }

    observe(frame) {
        for (const panel of this.panels.values()) {
            const state = panel.state;
            const pending = state.pending;
            // The metadata socket can deliver a frame before its control acknowledgement.
            if (pending?.command === 'submit' && !pending.observed &&
                matchingPromptResult(frame, panel.target, this.session.sessionId, pending.request)) {
                pending.observed = true;
            }
            if (!state.observed && matchingPromptResult(frame, panel.target, this.session.sessionId, state.active)) {
                state.observed = true;
                panel.render();
            }
        }
    }

    focus(panel) {
        if (this.focused !== panel && this.drawing) {
            const previous = this.drawing;
            this.stopDrawing();
            previous.fields.draw.setAttribute('aria-pressed', 'false');
        }
        this.focused = panel;
    }

    disclose(panel) {
        if (panel.node.open) {
            this.focus(panel);
        } else if (this.focused === panel) {
            this.stopDrawing();
            this.focused = null;
            this.live.hidden = true;
        }
        this.refresh();
    }

    liveAvailable() {
        // Suspend only the live drawing surface, never the accepted runtime prompt.
        if (document.getElementById('roiEditor')?.hidden === false) return false;
        if (!this.video.videoWidth || !this.video.videoHeight || document.body.matches('.video-feed-hidden, .is-feed-paused')) {
            return false;
        }
        const style = getComputedStyle(this.video);
        if (style.objectPosition !== '50% 50%' || style.objectFit !== 'contain') {
            return false;
        }
        for (let element = this.video; element; element = element.parentElement) {
            const css = getComputedStyle(element);
            if (css.transform !== 'none' || (css.rotate && css.rotate !== 'none')
                || (css.scale && !['1', 'none'].includes(css.scale))
                || (css.translate && css.translate !== 'none')
                || (css.zoom && !['1', 'normal'].includes(css.zoom))) {
                return false;
            }
        }
        return true;
    }

    paint(panel) {
        const visual = panel.mode === 'VPRM';
        const reference = panel.drafts.VPRM.reference;
        if (this.focused === panel) {
            this.live.hidden = !panel.node.open || !panel.node.isConnected || panel.blocked
                || !panel.target.route_supported || panel.mode !== 'BPRM' || !this.liveAvailable();
        }
        const surface = visual ? panel.sections.reference : this.live;
        if (surface.hidden || (visual ? !reference : this.focused !== panel)) {
            return;
        }
        const rect = calculateContainedRect(surface.clientWidth, surface.clientHeight,
            visual ? reference.width : this.video.videoWidth, visual ? reference.height : this.video.videoHeight);
        const {applied, active} = panel.state;
        const sameSource = active?.format === panel.mode && (!visual || reference?.number === applied.snapshotNumber);
        const accepted = sameSource ? (visual ? applied.box : applied) : null;
        showBox(surface, true, accepted, rect);
        const draft = visual ? panel.draft.box : panel.draft;
        showBox(surface, false, panel.isApplied() ? null : draft, rect);
    }

    stopDrawing() {
        if (this.pointer && this.surface.hasPointerCapture(this.pointer.id)) {
            this.surface.releasePointerCapture(this.pointer.id);
        }
        this.pointer = null;
        this.surface?.classList.remove('is-drawing');
        this.drawing = null;
    }

    toggleDrawing(panel) {
        const wasDrawing = this.drawing === panel;
        this.stopDrawing();
        this.focus(panel);
        if (!wasDrawing) {
            this.drawing = panel;
            this.surface = panel.mode === 'VPRM' ? panel.sections.reference : this.live;
            this.surface.classList.add('is-drawing');
        }
        this.refresh();
    }

    bindDrawing(surface) {
        const point = (event, clamp) => {
            const rect = surface.getBoundingClientRect();
            const reference = this.drawing.mode === 'VPRM' ? this.drawing.draft.reference : null;
            return promptPoint(event.clientX - rect.left, event.clientY - rect.top, rect.width, rect.height,
                reference?.width || this.video.videoWidth, reference?.height || this.video.videoHeight, clamp);
        };
        surface.onpointerdown = event => {
            if (!this.drawing || this.surface !== surface || this.pointer || event.button !== 0) {
                return;
            }
            const start = point(event, false);
            if (start) {
                event.preventDefault();
                surface.setPointerCapture(event.pointerId);
                this.pointer = {id: event.pointerId, start};
            }
        };
        surface.onpointermove = event => {
            if (!this.pointer || this.surface !== surface || this.pointer.id !== event.pointerId) {
                return;
            }
            const end = point(event, true);
            if (end) {
                const {start} = this.pointer;
                this.drawing.updateBox({left: Math.min(start.x, end.x), top: Math.min(start.y, end.y),
                    right: Math.max(start.x, end.x), bottom: Math.max(start.y, end.y)});
            }
        };
        surface.onpointerup = surface.onpointercancel = surface.onlostpointercapture = event => {
            if (this.surface === surface && this.pointer?.id === event.pointerId) {
                this.stopDrawing();
                this.refresh();
            }
        };
    }
}
