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

import {textPromptGroups, validPromptBox} from './prompt-inputs.js';
import {capturePromptReference} from './prompt-reference.js';

const modes = [
    ['TPRM', 'Text categories'],
    ['BPRM', 'Within defined box'],
    ['VPRM', 'Video snapshot'],
];
const edges = ['left', 'top', 'right', 'bottom'];

export class PromptPanel {
    constructor(target, panels) {
        this.target = target;
        this.panels = panels;
        this.node = document.getElementById('prompt-panel').content.firstElementChild.cloneNode(true);
        this.form = this.node.querySelector('form');
        this.fields = this.form.elements;
        this.sections = Object.fromEntries(Array.from(this.form.querySelectorAll('[data-section]'),
            element => [element.dataset.section, element]));
        this.blocked = '';
        this.drafts = {TPRM: '', BPRM: {left: 0.25, top: 0.25, right: 0.75, bottom: 0.75},
            VPRM: {reference: null, box: null}};
        this.snapshotNumber = 0;
        this.updateFormats();

        this.fields.format.onchange = () => {
            this.panels.stopDrawing();
            this.showDraft();
            this.edited();
        };
        this.fields.categories.oninput = () => {
            this.drafts.TPRM = this.fields.categories.value;
            this.edited();
        };
        for (const key of edges) {
            this.fields[key].oninput = () => {
                const box = Object.fromEntries(edges.map(edge => [edge, this.fields[edge].valueAsNumber]));
                this.setBox(box);
                this.edited();
            };
        }
        this.fields.capture.onclick = () => this.capture();
        this.fields.draw.onclick = () => this.panels.toggleDrawing(this);
        this.fields.clear.onclick = () => this.submit('cancel');
        this.form.onsubmit = event => {
            event.preventDefault();
            this.submit('submit');
        };
        this.node.ontoggle = () => this.panels.disclose(this);
        this.showDraft();
    }

    updateFormats() {
        const previous = this.mode;
        this.fields.format.replaceChildren();
        for (const [format, label] of modes) {
            if (this.capability(format)) {
                this.fields.format.add(new Option(label, format));
            }
        }
        if (this.capability(previous)) {
            this.fields.format.value = previous;
        }
    }

    capability(format) {
        return this.target.formats.find(item => item.format === format && item.major === 1 && item.minor === 0);
    }

    get mode() { return this.fields.format.value; }
    get draft() { return this.drafts[this.mode]; }
    get state() { return this.panels.session.state(this.target.target); }

    setBox(box) {
        if (this.mode === 'VPRM') {
            this.drafts.VPRM = {...this.draft, box};
        } else {
            this.drafts.BPRM = box;
        }
    }

    updateBox(box) {
        this.setBox(box);
        this.showDraft();
        this.edited();
    }

    edited() {
        this.state.message = '';
        this.panels.focus(this);
        this.render();
    }

    showDraft() {
        const box = this.mode === 'BPRM' ? this.draft : this.drafts.VPRM.box;
        for (const edge of edges) {
            this.fields[edge].value = box?.[edge] ?? '';
        }
    }

    capture() {
        try {
            const reference = capturePromptReference(this.panels.video, this.capability('VPRM'));
            reference.number = ++this.snapshotNumber;
            this.drafts.VPRM = {reference, box: null};
            this.sections.reference.replaceChildren(reference.canvas);
            this.panels.stopDrawing();
            this.showDraft();
            this.edited();
        } catch (error) {
            this.state.message = error.message;
            this.render();
        }
    }

    draftError() {
        if (this.mode === 'TPRM') {
            try {
                textPromptGroups(this.draft, this.capability('TPRM'));
            } catch (error) {
                return error.message;
            }
            return '';
        }
        if (this.mode === 'VPRM' && !this.draft.reference) {
            return 'Take a snapshot to select an example.';
        }
        const box = this.mode === 'BPRM' ? this.draft : this.draft?.box;
        return validPromptBox(box) ? '' : 'Enter or draw a box.';
    }

    submit(command) {
        if (command === 'submit' ? this.fields.apply.disabled : this.fields.clear.disabled) {
            return;
        }
        try {
            this.panels.session.command(this.target.target, command, this.draft, this.mode);
        } catch (error) {
            this.state.message = error.message;
        }
        this.panels.refresh();
    }

    isApplied() {
        const {active, applied} = this.state;
        if (!active || active.format !== this.mode) {
            return false;
        }
        if (this.mode === 'TPRM') {
            return this.draft === applied;
        }
        const visual = this.mode === 'VPRM';
        if (visual && this.draft.reference?.number !== applied.snapshotNumber) {
            return false;
        }
        const draftBox = visual ? this.draft.box : this.draft;
        const appliedBox = visual ? applied.box : applied;
        return draftBox && edges.every(key => draftBox[key] === appliedBox[key]);
    }

    render() {
        const {state, fields, sections} = this;
        const text = this.mode === 'TPRM';
        const visual = this.mode === 'VPRM';
        const reference = this.drafts.VPRM.reference;
        const blocked = this.blocked || (!this.target.route_supported && this.target.reason)
            || (!this.target.route_supported && 'Display route unavailable.')
            || (!this.mode && 'No supported prompt formats.');
        const error = this.draftError();
        const busy = this.panels.session.busy;
        const applied = this.isApplied();

        fields.format.disabled = Boolean(blocked);
        sections.text.hidden = !text;
        fields.categories.disabled = Boolean(blocked);
        sections.coordinates.hidden = text;
        for (const key of edges) {
            // Inactive coordinates must be excluded from native form validation.
            fields[key].disabled = text || Boolean(blocked) || (visual && !reference);
        }
        sections.draw.hidden = text;
        fields.capture.hidden = !visual;
        // The pause overlay shows a frozen frame while the video can still advance.
        fields.capture.disabled = Boolean(blocked || globalThis.OPK_FEED_PAUSED) || this.panels.video.readyState < 2;
        fields.draw.disabled = Boolean(blocked) || (visual ? !reference : !this.panels.liveAvailable());
        fields.draw.setAttribute('aria-pressed', String(this.panels.drawing === this));
        sections.reference.hidden = !visual || !reference;
        fields.apply.disabled = Boolean(blocked || error) || busy || applied;
        fields.clear.disabled = busy || !state.active;

        let status = applied ? 'Changes applied.' : 'Changes not applied yet.';
        if (blocked) {
            status = blocked;
        } else if (state.pending) {
            status += ' Waiting for acknowledgement.';
        } else if (state.message || error) {
            status += ' ' + (state.message || error);
        }
        if (state.active) {
            status += ` Active revision ${state.active.revision}`;
            if (state.active.format === 'VPRM') {
                status += `, snapshot ${state.applied.snapshotNumber}`;
            }
            status += state.observed ? ' observed on a frame.' : ' awaiting a frame.';
        }
        if (sections.status.textContent !== status) {
            sections.status.textContent = status;
        }
        this.panels.paint(this);
    }
}
