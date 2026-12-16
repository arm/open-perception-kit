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

import assert from "node:assert/strict";
import {readFileSync} from "node:fs";
import test from "node:test";

class FakeClassList {
  constructor(owner) {
    this.owner = owner;
    this.values = new Set();
  }

  add(...names) {
    names.forEach((name) => this.values.add(name));
    this.sync();
  }

  remove(...names) {
    names.forEach((name) => this.values.delete(name));
    this.sync();
  }

  toggle(name, force) {
    const enabled = force === undefined ? !this.values.has(name) : Boolean(force);
    if (enabled) {
      this.values.add(name);
    } else {
      this.values.delete(name);
    }
    this.sync();
    return enabled;
  }

  contains(name) {
    return this.values.has(name);
  }

  sync() {
    this.owner._className = [...this.values].join(" ");
  }
}

class FakeElement {
  constructor(tagName) {
    this.tagName = tagName.toUpperCase();
    this.children = [];
    this.attributes = new Map();
    this.listeners = new Map();
    this.classList = new FakeClassList(this);
    this.style = {};
    this.dataset = {};
    this.textContent = "";
    this.title = "";
    this.checked = false;
    this.disabled = false;
    this._className = "";
    this._innerHTML = "";
  }

  set className(value) {
    this._className = value;
    this.classList.values = new Set(value.split(/\s+/).filter(Boolean));
  }

  get className() {
    return this._className;
  }

  set innerHTML(value) {
    this._innerHTML = value;
    this.children = [];
  }

  get innerHTML() {
    return this._innerHTML;
  }

  appendChild(child) {
    child.parentElement = this;
    this.children.push(child);
    return child;
  }

  append(...children) {
    children.forEach((child) => this.appendChild(child));
  }

  contains(element) {
    return element === this || this.children.some(child => child.contains(element));
  }

  cloneNode(deep) {
    const copy = new FakeElement(this.tagName);
    copy.className = this.className;
    copy.attributes = new Map(this.attributes);
    if (deep) copy.children = this.children.map(child => child.cloneNode(true));
    return copy;
  }

  remove() { this.removed = true; }

  querySelectorAll(selector) {
    const matches = [];
    for (const child of this.children) {
      if (child.tagName === selector.toUpperCase()) matches.push(child);
      matches.push(...child.querySelectorAll(selector));
    }
    return matches;
  }

  setAttribute(name, value) {
    this.attributes.set(name, String(value));
  }

  getAttribute(name) {
    return this.attributes.get(name) ?? null;
  }

  addEventListener(type, listener) {
    this.listeners.set(type, listener);
  }

  dispatchEvent(event) {
    this.listeners.get(event.type)?.(event);
  }

  closest(selector) {
    if (selector.split(',').some(part => {
      const name = part.trim();
      return name.startsWith('.') ? this.classList.contains(name.slice(1)) : this.tagName === name.toUpperCase();
    })) return this;
    return this.parentElement?.closest(selector) ?? null;
  }

  getBoundingClientRect() {
    return {left: 0, top: 0};
  }

  querySelector(selector) {
    return findElement(this, (element) => {
      if (selector.startsWith(".")) {
        return element.classList.values.has(selector.slice(1));
      }
      return element.tagName === selector.toUpperCase();
    });
  }
}

function findElement(root, predicate) {
  for (const child of root.children) {
    if (predicate(child)) return child;
    const nested = findElement(child, predicate);
    if (nested) return nested;
  }
  return null;
}

const modelsContainer = new FakeElement("div");
const adaptiveRuntimeNotice = new FakeElement("p");
const muteButton = new FakeElement("button");
const muteText = new FakeElement("span");
muteText.className = "video-control-text";
muteButton.appendChild(muteText);
const muteIcon = new FakeElement("span");
const microphoneButton = new FakeElement("button");
const microphoneIcon = new FakeElement("span");
const microphoneStatus = new FakeElement("div");

globalThis.document = {
  body: new FakeElement("body"),
  createElement: (tagName) => new FakeElement(tagName),
  getElementById: (id) => {
    if (id === "models-container") return modelsContainer;
    if (id === "modelAdaptiveRuntimeNotice") return adaptiveRuntimeNotice;
    if (id === "video") return new FakeElement("video");
    if (id === "muteUnmuteBtn") return muteButton;
    if (id === "muteUnmuteIcon") return muteIcon;
    if (id === "microphoneBtn") return microphoneButton;
    if (id === "microphoneIcon") return microphoneIcon;
    if (id === "microphoneStatus") return microphoneStatus;
    if (["cameraBtn", "cameraIcon", "cameraStatus"].includes(id)) return new FakeElement("span");
    return null;
  },
};
globalThis.location = {
  href: "http://localhost:9999/",
  protocol: "http:",
  hostname: "localhost",
  port: "9999",
};
globalThis.window = {
  OPK_CONFIG: {ctrlPort: 8001},
  addEventListener() {},
  dispatchEvent() {},
};
globalThis.CustomEvent = function CustomEvent(type, init) {
  this.type = type;
  this.detail = init?.detail;
};

const sentMessages = [];
let controlSocket;
globalThis.WebSocket = class {
  static CONNECTING = 0;
  static OPEN = 1;

  constructor() {
    this.readyState = WebSocket.OPEN;
    controlSocket = this;
  }

  send(payload) {
    sentMessages.push(JSON.parse(payload));
  }
};

const {modelsManager} = await import("../src/models.js");

test("selector preserves the reported pipeline order", () => {
  const models = [
    "yolo26n-320",
    "ultraface-rfb-320",
    "nitec-resnet-18",
    "mobilegaze-mobilenet-v2",
  ].map((id) => JSON.parse(readFileSync(
    new URL(`../../../config/models/${id}/opchain.json`, import.meta.url), "utf8")));

  modelsManager.render([...models].reverse(), null, {state: 'PLAYING'});

  assert.deepEqual(
    modelsContainer.children.map((item) => item.getAttribute("data-model-name")),
    [...models].reverse().map((model) => model.name),
  );
  const stages = models.map((model, index) => ({...model, element_name: `model-${index}`, modelGroup: 'inference'}));
  const editor = {modelGroups: [{id: 'inference'}], configurationId: 7};
  const stopped = {state: 'READY', pending: '', busy: false};
  const editButtons = () => modelsContainer.children.flatMap(item => item.querySelector('.model-edit-actions').children);
  for (const state of [null, {...stopped, state: 'PLAYING'}, {...stopped, state: 'PAUSED'},
    {...stopped, pending: 'PLAYING'}, {...stopped, busy: true}]) {
    modelsManager.render(stages, editor, state);
    assert.ok(editButtons().every(button => button.disabled));
    assert.ok(editButtons().every(button => button.hidden));
    assert.ok(modelsContainer.children.every(item => item.querySelector('.model-edit-actions').hidden));
  }
  modelsManager.render(stages, editor, stopped);
  assert.ok(editButtons().every(button => button.hidden), 'stopped does not imply editing');
  modelsManager.beginEditing();
  assert.equal(modelsManager.editMode, false, 'wait for the server to grant ownership');
  assert.deepEqual(sentMessages.at(-1), {type: 'model_edit_session', active: true});
  modelsManager.acceptEditSession({active: false, error: 'This pipeline is being edited in another session.'});
  assert.equal(modelsManager.editMode, false);
  assert.match(modelsManager.editNotice, /another session/);
  modelsManager.render(stages, {...editor, editing: true}, stopped);
  const beforeLockedClick = sentMessages.length;
  modelsManager.beginEditing();
  assert.equal(sentMessages.length, beforeLockedClick);
  assert.equal(modelsManager.editMode, false);
  modelsManager.render(stages, editor, stopped);
  modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
  const items = () => modelsContainer.children.filter(item => item.classList.contains('model-item'));
  const handle = items()[0].querySelector('.model-drag-handle');
  assert.equal(handle.getAttribute('aria-disabled'), 'false');
  assert.equal(handle.hidden, false);
  modelsManager.discardEdits();
  assert.deepEqual(modelsManager.models.map(model => model.element_name), stages.map(model => model.element_name));

});

test("selector renders task and model details from descriptor metadata", () => {
  const model = {
    active: false,
    displayName: "YOLOv11n",
    element_name: "opkinfer1",
    name: "YoloV11",
    runtime: "ONNX",
    task: "Object detection",
    providedOutputs: [{payloadType: "open_perception_kit.metadata.BoxDetections", producerId: "opkinfer1/detector"}],
  };

  modelsManager.render([model], null, {state: 'PLAYING'});

  const item = modelsContainer.children[0];
  const task = item.querySelector(".model-task");
  const details = item.querySelector(".model-details");
  const toggle = item.querySelector("input");

  assert.equal(item.getAttribute("data-model-name"), "YoloV11");
  assert.equal(item.getAttribute("data-model-element-name"), "opkinfer1");
  assert.equal(task.textContent, "Object detection");
  assert.equal(details.textContent, "YOLOv11n (ONNX)");
  assert.equal(item.querySelector(".model-dependency-info"), null);
  assert.equal(item.querySelector(".model-copy").title, "Object detection - YOLOv11n (ONNX)");
  assert.equal(toggle.getAttribute("aria-label"), "Toggle Object detection - YOLOv11n (ONNX)");

  toggle.checked = true;
  toggle.dispatchEvent({type: "change"});

  assert.deepEqual(sentMessages.at(-1), {
    type: "model_toggle",
    name: "opkinfer1",
  });
});

test('inference frequency shows only the controls for the selected mode', () => {
  const configured = [
    {name: 'Detector', element_name: 'detector', active: true,
      adaptiveInference: {eligible: true, enabled: true, targetFps: 24.5, n: 0, maxN: 4}},
    {name: 'Classifier', element_name: 'classifier', active: true,
      adaptiveInference: {eligible: true, enabled: false, targetFps: 18, n: 3, maxN: 7}},
    {name: 'Audio inference', element_name: 'audio', active: true,
      adaptiveInference: {eligible: false, enabled: false, targetFps: 24, n: 0, maxN: 2}},
  ].map(model => ({...model, modelGroup: 'main'}));
  const editor = {configurationId: 31, modelGroups: [{id: 'main'}]};
  const cards = () => modelsContainer.children.map(item => {
    const group = item.querySelector('.model-adaptive');
    if (!group) return null;
    assert.equal(group.tagName, 'FIELDSET');
    const details = item.querySelector('details');
    assert.equal(details.querySelector('summary').children[0].textContent, 'Inference frequency');
    const modes = group.querySelector('.model-frequency-modes');
    assert.equal(modes.getAttribute('role'), 'radiogroup');
    assert.deepEqual(modes.children.map(label => label.querySelector('span').textContent),
      ['Target FPS', 'Fixed Interval']);
    const [target, fixed] = modes.querySelectorAll('input');
    assert.ok(target.name && target.name === fixed.name);
    assert.ok(target.type === 'radio' && fixed.type === 'radio');
    assert.notEqual(target.checked, fixed.checked);
    const rows = group.querySelector('.model-frequency-fields').children;
    assert.deepEqual(rows.map(row => row.inert), [!target.checked, target.checked]);
    const fields = rows.find(row => !row.inert).children;
    assert.deepEqual(fields.map(field => field.querySelector('label').textContent),
      target.checked ? ['Target FPS', 'Max frame interval'] : ['Inference frames interval']);
    for (const field of fields) {
      const input = field.querySelector('input');
      assert.equal(field.querySelector('label').htmlFor, input.id);
      assert.equal(field.children.length, 2);
      assert.equal(field.children[1], input);
    }
    const help = rows.find(row => !row.inert).querySelector('.model-adaptive-help');
    const tooltip = help.querySelector('.model-dependency-popup');
    assert.equal(help.getAttribute('tabindex'), '0');
    assert.equal(help.getAttribute('aria-describedby'), tooltip.id);
    assert.equal(tooltip.getAttribute('role'), 'tooltip');
    return {target, fixed, inputs: fields.map(field => field.querySelector('input')),
      hint: group.querySelector('.model-adaptive-hint').textContent};
  });
  const render = (state, models = configured, extraState = {}) =>
    modelsManager.render(models, editor, {state, ...extraState});
  render('READY');
  let [detector, classifier, audio] = cards();
  assert.deepEqual(detector.inputs.map(input => input.value), ['24.5', '4']);
  assert.deepEqual(classifier.inputs.map(input => input.value), ['3']);
  assert.ok(detector.inputs.every(input => !input.disabled));
  assert.ok([audio.target, audio.fixed, ...audio.inputs].every(input => input.disabled));
  assert.equal(audio.hint, 'Outside the video feedback path');
  assert.equal(adaptiveRuntimeNotice.hidden, true);
  render('READY', [{...configured[0], adaptiveInference: {...configured[0].adaptiveInference, currentN: 2}},
    ...configured.slice(1)]);
  assert.equal(cards()[0].inputs[0], detector.inputs[0]);
  for (const [state, extra] of [['PLAYING', {}], ['PAUSED', {}], ['READY', {pending: 'PLAYING'}]]) {
    render(state, configured, extra);
    [detector, classifier] = cards();
    assert.equal(detector.target.checked, true);
    assert.equal(detector.fixed.disabled, Boolean(extra.pending));
    assert.ok(detector.inputs.every(input => input.disabled));
    assert.equal(detector.hint, 'Stop the pipeline to edit these values.');
    assert.equal(classifier.target.disabled, true);
    assert.equal(classifier.inputs[0].disabled, Boolean(extra.pending));
    assert.equal(classifier.hint, 'Target FPS is in use by Detector.');
  }
  render('READY', [{...configured[0], active: false}, ...configured.slice(1)]);
  assert.equal(cards()[0], null);
  assert.equal(cards()[1].target.disabled, false);
  const activation = modelsContainer.children[0].querySelector('.model-actions').querySelector('input');
  activation.checked = true;
  activation.dispatchEvent({type: 'change'});
  assert.deepEqual(sentMessages.at(-1), {type: 'model_toggle', name: 'detector'});
  assert.equal(cards()[0], null);
  render('READY', [{...configured[0], adaptiveInference: {...configured[0].adaptiveInference, n: 6}}]);
  assert.equal(cards()[0].fixed.checked, true);
  assert.equal(cards()[0].inputs[0].value, '6');
});

test('pipeline editing hides frequency controls and preserves each dropdown on exit', () => {
  const models = ['first-stage', 'second-stage'].map(name => ({
    name, element_name: name, modelGroup: 'video', active: true,
    adaptiveInference: {eligible: true, enabled: false, n: 3, targetFps: 24, maxN: 4},
  }));
  const editor = {configurationId: 32, modelGroups: [{id: 'video'}]};
  const stopped = {state: 'READY'};
  modelsManager.render(models, editor, stopped);
  const first = modelsContainer.querySelector('details');
  first.open = true;
  first.dispatchEvent({type: 'toggle'});
  for (const exit of ['discardEdits', 'saveEdits']) {
    modelsManager.beginEditing();
    modelsManager.acceptEditSession({active: true});
    assert.equal(modelsManager.editMode, true);
    assert.equal(modelsContainer.querySelector('.model-frequency'), null);
    modelsManager.render(models, {...editor, editing: true}, stopped);
    assert.equal(modelsContainer.querySelector('.model-frequency'), null);
    modelsManager[exit]();
    const panels = modelsContainer.querySelectorAll('details');
    assert.deepEqual(panels.map(panel => panel.open), [true, false]);
    assert.equal(panels[0].querySelector('.model-frequency-value').textContent, 'Every 3 frames');
    modelsManager.render(models, editor, stopped);
  }
});

test('changing frequency clears and restores the last fixed interval after acknowledgement', async () => {
  const render = (enabled, n) => modelsManager.render([{name: 'Camera', element_name: 'camera', active: true,
    modelGroup: 'main', adaptiveInference: {eligible: true, enabled, n, targetFps: 24, maxN: 4}}],
    {configurationId: 33, modelGroups: [{id: 'main'}]}, {state: 'PLAYING'});
  const choose = index => {
    const option = modelsContainer.querySelector('.model-frequency-modes').querySelectorAll('input')[index];
    option.checked = true;
    option.dispatchEvent({type: 'change'});
  };
  const confirm = async (setting, value, enabled, n) => {
    const command = sentMessages.at(-1);
    assert.deepEqual([command.setting, command.value], [setting, value]);
    render(enabled, n);
    await controlSocket.onmessage({data: JSON.stringify({
      type: 'model_adaptive_inference_result', requestId: command.requestId})});
  };
  render(true, 0);
  const details = modelsContainer.querySelector('details');
  const rows = details.querySelector('.model-frequency-fields').children;
  const radios = details.querySelector('.model-frequency-modes');
  const summary = details.querySelector('.model-frequency-value');
  assert.equal(details.open, false);
  assert.equal(summary.textContent, 'Target 24 FPS');
  details.open = true;
  details.dispatchEvent({type: 'toggle'});
  const stable = (target, expected) => {
    assert.equal(modelsContainer.querySelector('details'), details);
    assert.equal(details.open, true);
    assert.equal(details.querySelector('.model-frequency-modes'), radios);
    assert.equal(details.querySelector('.model-frequency-fields').children, rows);
    assert.deepEqual(rows.map(row => row.inert), [!target, target]);
    assert.equal(summary.textContent, expected);
    assert.equal(details.querySelector('.model-adaptive-feedback').hidden, true);
  };
  choose(1);
  stable(false, 'Every frame');
  await confirm('enabled', false, false, 0);
  stable(false, 'Every frame');
  await confirm('n', 1, false, 1);
  stable(false, 'Every frame');
  render(false, 3);
  choose(0);
  stable(true, 'Target 24 FPS');
  await confirm('enabled', true, true, 3);
  stable(true, 'Target 24 FPS');
  await confirm('n', 0, true, 0);
  stable(true, 'Target 24 FPS');
  choose(1);
  stable(false, 'Every 3 frames');
  await confirm('enabled', false, false, 0);
  stable(false, 'Every 3 frames');
  await confirm('n', 3, false, 3);
  stable(false, 'Every 3 frames');
  const interval = modelsContainer.querySelector('.model-frequency-fields').children[1].querySelector('input');
  interval.valueAsNumber = 0;
  interval.dispatchEvent({type: 'change'});
  await confirm('n', 0, false, 0);
});

test('a connected legacy runtime gets one notice for the model list', () => {
  const legacy = [{name: 'Detector', active: true}, {name: 'Classifier', active: true}];
  modelsManager.render(legacy, null, {state: 'READY'});
  assert.equal(adaptiveRuntimeNotice.hidden, false);
  const index = readFileSync(new URL('./index.html', import.meta.url), 'utf8');
  assert.match(index, /id="modelAdaptiveRuntimeNotice"[^>]*>This OPK runtime doesn’t support adaptive inference controls\.<\/p>\s*<div id="models-container"/);
  assert.equal(modelsContainer.children.length, 2);
  assert.ok(modelsContainer.children.every(card => !card.querySelector('details')));
  modelsManager.render([{...legacy[0], adaptiveInference: {eligible: false}}, legacy[1]], null, {state: 'READY'});
  assert.equal(adaptiveRuntimeNotice.hidden, true);
  modelsManager.render(legacy);
  assert.equal(adaptiveRuntimeNotice.hidden, true);
});

test('adaptive request feedback follows the current card and the authoritative report', async ({mock}) => {
  mock.timers.enable({apis: ['setTimeout']});
  const first = {element_name: 'first', name: 'First', modelGroup: 'main', opchainPath: '/chains/test.json',
    modelRevision: 0, active: true, adaptiveInference: {eligible: true, enabled: false, targetFps: 25, n: 0, maxN: 3}};
  const second = {...first, element_name: 'second', name: 'Second'};
  const render = (models = [first, second], pipeline = {state: 'PLAYING'}, configurationId = 8) =>
    modelsManager.render(models, {configurationId, modelGroups: [{id: 'main'}]}, pipeline);
  const card = name => modelsContainer.children.find(item => item.getAttribute('data-model-element-name') === name);
  const feedback = (name = 'first') => {
    const group = card(name).querySelector('.model-adaptive');
    return group?.getAttribute('aria-busy') === 'true' ? 'pending'
      : group?.querySelector('.model-adaptive-feedback').textContent || undefined;
  };
  const toggle = (target = true) => card('first').querySelector('.model-frequency-modes').querySelectorAll('input')[target ? 0 : 1];
  const requestToggle = checked => {
    const control = toggle(checked);
    control.checked = true;
    control.dispatchEvent({type: 'change'});
    return sentMessages.at(-1);
  };
  const receive = (requestId, error) => controlSocket.onmessage({
    data: JSON.stringify({type: 'model_adaptive_inference_result', requestId, error}),
  });
  const enabled = {...first, adaptiveInference: {...first.adaptiveInference, enabled: true}};

  render();
  const firstRequest = requestToggle(true);
  assert.deepEqual(firstRequest, {type: 'model_adaptive_inference', name: 'first', modelGroup: 'main',
    configurationId: 8, setting: 'enabled', value: true, requestId: firstRequest.requestId});
  assert.ok(firstRequest.requestId);
  assert.equal(feedback(), 'pending');
  assert.equal(feedback('second'), undefined);
  assert.equal(toggle().checked, true);
  assert.equal(toggle().getAttribute('aria-disabled'), 'true');
  assert.equal(card('first').querySelector('.model-adaptive-feedback').hidden, true);
  await receive('other-request', 'Unrelated error');
  assert.equal(feedback(), 'pending');
  render([enabled, second]);
  await receive(firstRequest.requestId);
  assert.equal(feedback(), undefined);
  assert.equal(toggle().checked, true);

  const rejected = requestToggle(false);
  render([enabled, second]);
  await receive(rejected.requestId, 'The switch update was rejected.');
  assert.equal(toggle().checked, true);
  assert.equal(feedback(), 'The switch update was rejected.');
  assert.equal(feedback('second'), undefined);

  const timedOut = requestToggle(false);
  mock.timers.tick(4999);
  assert.equal(feedback(), 'pending');
  mock.timers.tick(1);
  assert.match(feedback(), /Timed out/);
  await receive(timedOut.requestId, 'Late reply');
  assert.match(feedback(), /Timed out/);

  requestToggle(false);
  render([enabled, second], null);
  assert.match(feedback(), /connection lost/);
  render([enabled, second]);
  const deactivated = requestToggle(false);
  render([{...first, active: false}, second]);
  assert.equal(card('first').querySelector('.model-adaptive'), null);
  await receive(deactivated.requestId, 'Deactivated model');
  render([enabled, second]);
  assert.equal(feedback(), undefined);
  const replaced = requestToggle(false);
  render([second, enabled], {state: 'PLAYING'}, 9);
  assert.equal(feedback(), 'pending');
  const revised = {...enabled, modelRevision: 1};
  render([revised, second], {state: 'READY'}, 10);
  await receive(replaced.requestId, 'Old revision');
  assert.equal(feedback(), undefined);

  const removed = requestToggle(false);
  render([second], {state: 'READY'}, 11);
  await receive(removed.requestId, 'Removed model');
  render([revised, second], {state: 'READY'}, 12);
  assert.equal(feedback(), undefined);
});

test("dependent models show their provider networks beside the toggle", () => {
  modelsManager.render([
    {
      active: false,
      displayName: "L2CS MobileGaze",
      element_name: "opkinfer2",
      name: "GazeDetection",
      requiredInputs: [{consumerId: "roi", inputId: "input", payloadType: "open_perception_kit.metadata.BoxDetections", producerId: "opkinfer1/detector"}],
    },
    {
      active: false,
      displayName: "UltraFace",
      element_name: "opkinfer1",
      name: "Ultraface",
      providedOutputs: [{payloadType: "open_perception_kit.metadata.BoxDetections", producerId: "opkinfer1/detector"}],
      task: "Face detection",
    },
    {
      active: false,
      displayName: "YOLOv11n",
      element_name: "opkinfer0",
      name: "YoloV11",
      providedOutputs: [{payloadType: "open_perception_kit.metadata.Classifications", producerId: "opkinfer0/output"}],
    },
  ], null, {state: 'PLAYING'});

  const dependentItem = modelsContainer.children.find(
    (item) => item.getAttribute("data-model-name") === "GazeDetection");
  const actions = dependentItem.querySelector(".model-actions");
  const dependencyInfo = actions.querySelector(".model-dependency-info");
  const dependencyPopup = dependencyInfo.querySelector(".model-dependency-popup");

  const dependencyIcon = dependencyInfo.querySelector(".model-dependency-icon");
  assert.equal(dependencyIcon.tagName, "SPAN");
  assert.equal(dependencyIcon.getAttribute("data-icon"), "info");
  assert.equal(dependencyIcon.getAttribute("aria-hidden"), "true");
  assert.equal(dependencyPopup.querySelector(".model-dependency-heading").textContent, "Depends on:");
  assert.equal(dependencyPopup.querySelector("li").textContent, "Face detection (off)");
  assert.equal(dependencyInfo.getAttribute("aria-label"), "Depends on: Face detection (off)");
  assert.equal(actions.children[0], dependencyInfo);
  assert.equal(actions.children[1].tagName, "LABEL");
});

test("dependent models identify missing providers", () => {
  modelsManager.render([{
    active: false,
    element_name: "opkinfer0",
    name: "GazeDetection",
    providedOutputs: "humanFace",
    requiredInputs: [null, {}, {consumerId: "roi", inputId: "input", payloadType: "open_perception_kit.metadata.BoxDetections", producerId: "missing/output"}],
  }], null, {state: 'PLAYING'});

  const dependencyInfo = modelsContainer.children[0].querySelector(".model-dependency-info");
  assert.equal(dependencyInfo.getAttribute("aria-label"), "Depends on: Selected source unavailable");
  assert.equal(dependencyInfo.querySelector("li").textContent, "Selected source unavailable");
});

test("input choices use compatible observed upstream outputs and submit concrete bindings", () => {
  const payloadType = "open_perception_kit.metadata.BoxDetections";
  const first = {payloadType, producerId: "first/output"};
  const second = {payloadType, producerId: "second/output"};
  const binding = {consumerId: "crop", inputId: "input", ...first};
  const consumer = {name: "Consumer", element_name: "consumer", requiredInputs: [binding],
    availableInputs: [first, second]};
  modelsManager.render([
    {name: "First", element_name: "first", providedOutputs: [first]},
    {name: "Second", element_name: "second", providedOutputs: [second]},
    {name: "Downstream", element_name: "downstream", providedOutputs: [{payloadType, producerId: "downstream/output"}]},
    consumer,
  ], null, {state: 'PLAYING'});
  const item = modelsContainer.children.find(element => element.getAttribute("data-model-name") === "Consumer");
  const select = item.querySelector("select");
  assert.ok(select.getAttribute("aria-label"));
  assert.deepEqual(select.children.map(option => option.value), ["", first.producerId, second.producerId]);
  select.value = second.producerId;
  select.dispatchEvent({type: "change"});
  assert.deepEqual(sentMessages.at(-1), {type: "model_inputs", name: "consumer",
    bindings: [{...binding, producerId: second.producerId}]});

  for (const state of ['READY', 'PAUSED']) {
    modelsManager.render(modelsManager.serverModels, null, {state});
    const stoppedSelect = modelsContainer.children.at(-1).querySelector('select');
    assert.equal(stoppedSelect.disabled, false);
    stoppedSelect.value = '';
    stoppedSelect.dispatchEvent({type: 'change'});
    assert.equal(sentMessages.at(-1).bindings[0].producerId, '');
  }
  modelsManager.render(modelsManager.serverModels, null, null);
  const disconnectedSelect = modelsContainer.children.at(-1).querySelector('select');
  assert.equal(disconnectedSelect.disabled, true);
  const sentBeforeDisconnect = sentMessages.length;
  disconnectedSelect.dispatchEvent({type: 'change'});
  assert.equal(sentMessages.length, sentBeforeDisconnect);
});

test("successive edits send both current input selections before a server update", () => {
  const payloadType = "open_perception_kit.metadata.BoxDetections";
  const first = {payloadType, producerId: "first/output"};
  const second = {payloadType, producerId: "second/output"};
  const requiredInputs = [{consumerId: "reader", inputId: "left", ...first},
    {consumerId: "reader", inputId: "right", ...second}];
  modelsManager.render([
    {name: "First", element_name: "first", providedOutputs: [first]},
    {name: "Second", element_name: "second", providedOutputs: [second]},
    {name: "Consumer", element_name: "consumer", requiredInputs, availableInputs: [first, second]},
  ], null, {state: 'PLAYING'});
  const item = modelsContainer.children.find(element => element.getAttribute("data-model-name") === "Consumer");
  const selectors = item.querySelector(".model-copy").children
    .filter(child => child.classList.values.has("model-input-binding"))
    .map(label => label.querySelector("select"));
  selectors[0].value = second.producerId;
  selectors[0].dispatchEvent({type: "change"});
  selectors[1].value = first.producerId;
  selectors[1].dispatchEvent({type: "change"});
  assert.deepEqual(sentMessages.at(-1), {type: "model_inputs", name: "consumer", bindings: [
    {...requiredInputs[0], producerId: second.producerId}, {...requiredInputs[1], producerId: first.producerId},
  ]});
  assert.deepEqual(requiredInputs.map(input => input.producerId), [first.producerId, second.producerId]);
});

test("duplicate descriptor names retain unique element identities", () => {
  modelsManager.render([
    {
      active: false,
      displayName: "MobileNetV2",
      element_name: "opkinfer-onnx",
      name: "ImageNet",
      runtime: "ONNX",
      task: "Image classification",
    },
    {
      active: false,
      displayName: "MobileNetV2",
      element_name: "opkinfer-executorch",
      name: "ImageNet",
      runtime: "ExecuTorch",
      task: "Image classification",
    },
  ], null, {state: 'PLAYING'});

  assert.equal(modelsContainer.children.length, 2);
  assert.equal(modelsContainer.children[0].getAttribute("data-model-name"), "ImageNet");
  assert.equal(modelsContainer.children[1].getAttribute("data-model-name"), "ImageNet");
  assert.equal(modelsContainer.children[0].getAttribute("data-model-element-name"), "opkinfer-onnx");
  assert.equal(modelsContainer.children[1].getAttribute("data-model-element-name"), "opkinfer-executorch");
  assert.equal(modelsContainer.children[0].querySelector(".model-details").textContent,
    "MobileNetV2 (ONNX)");
  assert.equal(modelsContainer.children[1].querySelector(".model-details").textContent,
    "MobileNetV2 (ExecuTorch)");

  const secondToggle = modelsContainer.children[1].querySelector("input");
  secondToggle.checked = true;
  secondToggle.dispatchEvent({type: "change"});

  assert.deepEqual(sentMessages.at(-1), {
    type: "model_toggle",
    name: "opkinfer-executorch",
  });
});

test("duplicate output addresses remain visibly ambiguous instead of selecting a provider", () => {
  const output = {payloadType: "open_perception_kit.metadata.BoxDetections", producerId: "duplicate/output"};
  modelsManager.render([
    {name: "First", element_name: "one", providedOutputs: [output]},
    {name: "Second", element_name: "two", providedOutputs: [output]},
    {name: "Consumer", element_name: "consumer", availableInputs: [output],
      requiredInputs: [{consumerId: "crop", inputId: "input", ...output}]},
  ], null, {state: 'PLAYING'});
  const item = modelsContainer.children.find(element => element.getAttribute("data-model-name") === "Consumer");
  const select = item.querySelector("select");
  assert.equal(select.value, output.producerId);
  assert.equal(select.children[1].disabled, true);
  assert.match(select.children[1].textContent, /ambiguous/);
});

test("partial metadata remains readable", () => {
  modelsManager.render([
    {
      active: false,
      displayName: "Custom Accelerator Model",
      element_name: "custom-runtime",
      name: "CustomInternalName",
      runtime: "CustomRT",
    },
  ], null, {state: 'PLAYING'});

  const item = modelsContainer.children[0];

  assert.equal(item.querySelector(".model-task").textContent, "Custom Accelerator Model");
  assert.equal(item.querySelector(".model-details").textContent, "CustomRT");
  assert.equal(item.querySelector("input").getAttribute("aria-label"),
    "Toggle Custom Accelerator Model - CustomRT");
});

test("unknown model names render on one line without invented metadata", () => {
  modelsManager.render([
    {
      active: false,
      element_name: "custom0",
      name: "My Custom Chain",
    },
  ], null, {state: 'PLAYING'});

  const item = modelsContainer.children[0];

  assert.equal(item.querySelector(".model-task").textContent, "My Custom Chain");
  assert.equal(item.querySelector(".model-details"), null);
  assert.equal(item.querySelector("input").getAttribute("aria-label"),
    "Toggle My Custom Chain");
});

test("missing model names use an explicit fallback", () => {
  modelsManager.render([{active: false, element_name: "missing-name"}], null, {state: 'PLAYING'});

  const item = modelsContainer.children[0];
  assert.equal(item.querySelector(".model-task").textContent, "Unknown model");
  assert.equal(item.querySelector(".model-details"), null);
});


test("the model card and handle start a move, while controls and editing state gate it", () => {
  const models = ["first", "second"].map(name => ({name, element_name: name, modelGroup: "main"}));
  const editor = {configurationId: 7, modelGroups: [{id: "main"}]};
  modelsManager.render(models, editor, {state: "READY"});
  modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
  const item = modelsContainer.children.find(item => item.classList.contains('model-item'));
  const handle = item.querySelector('.model-drag-handle');
  assert.equal(handle.tagName, 'SPAN');
  assert.equal(handle.getAttribute('aria-hidden'), 'true');
  assert.equal(handle.getAttribute('tabindex'), null);
  assert.equal(handle.listeners.has('click'), false);
  assert.equal(item.draggable, true);
  item.getBoundingClientRect = () => ({left: 0, top: 0, width: 339, height: 240});
  let payload;
  const event = {type: 'dragstart', clientX: 5, clientY: 5,
    preventDefault() { throw new Error('Enabled card should allow dragging'); },
    dataTransfer: {setDragImage(preview) {
      assert.notEqual(preview, item);
      assert.ok(preview.classList.contains('model-drag-preview'));
      assert.equal(preview.style.width, '339px');
      assert.equal(preview.style.height, '240px');
      assert.equal(preview.querySelector('.model-insertion'), null);
    }, setData(type, value) { payload = value; }}};
  for (const target of [item, item.querySelector('.model-task'), handle]) {
    item.dispatchEvent({type: 'pointerdown', target});
    assert.equal(item.draggable, true);
    item.dispatchEvent(event);
    assert.equal(payload, 'first');
    assert.equal(modelsManager.draggedModel.name, 'first');
    item.dispatchEvent({type: 'dragend'});
    assert.equal(modelsManager.draggedModel, null);
    assert.equal(modelsManager.dragPreview, null);
  }
  for (const button of item.querySelector('.model-edit-actions').children.filter(button => button !== handle)) {
    item.dispatchEvent({type: 'pointerdown', target: button.children[0] || button});
    assert.equal(item.draggable, false);
    let blocked = false;
    item.dispatchEvent({type: 'dragstart', preventDefault() { blocked = true; }});
    assert.equal(blocked, true);
    assert.equal(modelsManager.draggedModel, null);
  }
  modelsManager.pipelineState = {state: 'PLAYING'};
  modelsManager.updateEditorControls();
  item.dispatchEvent({type: 'pointerdown', target: item});
  assert.equal(item.draggable, false);
  let blocked = false;
  item.dispatchEvent({type: 'dragstart', preventDefault() { blocked = true; }});
  assert.equal(blocked, true);
  modelsManager.discardEdits();
});

test('drop markers identify the insertion boundary and submit the matching final position', () => {
  const models = ['a', 'b', 'c', 'd'].map(name => ({name, element_name: name, modelGroup: 'main'}));
  for (const [source, target, y, expected, marker] of [
    [0, 2, 10, 1, 'model-drop-before'],
    [0, 2, 90, 2, 'model-drop-after'],
    [3, 1, 10, 1, 'model-drop-before'],
    [3, 1, 90, 2, 'model-drop-after'],
    [0, 1, 10, null, null],
  ]) {
    modelsManager.render(models, {configurationId: 8, modelGroups: [{id: 'main'}]}, {state: 'READY'});
    modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
    const item = modelsContainer.children.filter(item => item.classList.contains('model-item'))[target];
    item.getBoundingClientRect = () => ({top: 0, height: 100});
    modelsManager.draggedModel = {name: models[source].name, modelGroup: 'main', configurationId: 8, position: source};
    const before = sentMessages.length;
    item.dispatchEvent({type: 'dragover', clientY: y, preventDefault() {}, dataTransfer: {}});
    const boundary = target + (y >= 50 ? 1 : 0);
    const divider = modelsManager.insertionTargets.get(JSON.stringify(['main', boundary]));
    assert.equal(modelsManager.dropTarget, marker ? divider : null);
    if (marker) assert.ok(divider.classList.contains('model-drop-target'));
    item.dispatchEvent({type: 'dragleave', relatedTarget: item.children[0]});
    assert.equal(modelsManager.dropTarget, marker ? divider : null);
    item.dispatchEvent({type: 'dragleave', relatedTarget: null});
    assert.equal(modelsManager.dropTarget, null);
    item.dispatchEvent({type: 'drop', clientY: y, preventDefault() {}});
    assert.equal(modelsManager.dropTarget, null);
    assert.equal(item.classList.contains('model-drop-before'), false);
    assert.equal(item.classList.contains('model-drop-after'), false);
    assert.equal(sentMessages.length, before);
    if (expected !== null) assert.equal(modelsManager.models[expected].element_name, models[source].element_name);
    modelsManager.discardEdits();
  }
});

test("edit mode provides every insertion boundary and preserves model group positions", () => {
  const models = [
    {name: 'First', element_name: 'first', modelGroup: 'a'},
    {name: 'Second', element_name: 'second', modelGroup: 'a'},
  ];
  const editor = {configurationId: 7, modelGroups: [{id: 'empty'}, {id: 'a'}],
    availableOpChains: [{name: 'Inserted', path: '/inserted.json'}]};
  modelsManager.render(models, editor, {state: 'READY'});
  modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
  assert.equal(modelsManager.insertionButtons.length, 4);
  const originalPicker = modelsManager.openPicker;
  const selections = [];
  modelsManager.openPicker = (model, insertion) => selections.push(insertion);
  for (const button of modelsManager.insertionButtons) button.dispatchEvent({type: 'click'});
  assert.deepEqual(selections, [
    {modelGroup: 'empty', position: 0}, {modelGroup: 'a', position: 0},
    {modelGroup: 'a', position: 1}, {modelGroup: 'a', position: 2},
  ]);
  modelsManager.openPicker = originalPicker;
  modelsManager.submitEdit({action: 'add', modelGroup: 'empty', position: 0, path: '/inserted.json'});
  assert.deepEqual(modelsManager.models.map(model => model.modelGroup), ['empty', 'a', 'a']);
  modelsManager.render(models, editor, {state: 'PLAYING'});
  assert.equal(modelsManager.insertionButtons.length, 0);
  assert.equal(modelsManager.editMode, false);
});


test('saving a draft waits for server acknowledgements and maps newly added model names', () => {
  const models = [{name: 'Original', element_name: 'original', modelGroup: 'a'}];
  const editor = {configurationId: 20, modelGroups: [{id: 'a'}], availableOpChains: [{name: 'Added', path: '/added.json'}]};
  const state = {state: 'READY', busy: false, pending: '', error: ''};
  modelsManager.render(models, editor, state);
  modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
  const before = sentMessages.length;
  modelsManager.submitEdit({action: 'add', modelGroup: 'a', path: '/added.json', position: 0});
  const draftName = modelsManager.models[0].element_name;
  modelsManager.submitEdit({action: 'move', modelGroup: 'a', name: draftName, position: 1});
  assert.equal(sentMessages.length, before);
  modelsManager.saveEdits();
  assert.deepEqual(sentMessages.at(-1), {type:'model_edit', action:'add', modelGroup:'a', path:'/added.json', position:0, configurationId:20});
  modelsManager.render(models, editor, {...state, busy:true});
  assert.equal(sentMessages.length, before + 1);
  const added = {name: 'Added', opchainPath:'/added.json', element_name:'server-added', modelGroup:'a'};
  modelsManager.render([added, ...models], {...editor, configurationId:21}, state);
  assert.deepEqual(sentMessages.at(-1), {type:'model_edit', action:'move', modelGroup:'a', name:'server-added', position:1, configurationId:21});
  modelsManager.render([...models, added], {...editor, configurationId:22}, state);
  assert.equal(modelsManager.saveInProgress, false);
  assert.equal(modelsManager.editMode, false);
  assert.deepEqual(modelsManager.models.map(model=>model.element_name), ['original','server-added']);

  for (const failure of ['error', 'conflict', 'disconnect', 'timeout']) {
    modelsManager.render(models, editor, state);
    modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
    modelsManager.submitEdit({action: 'add', modelGroup: 'a', path: '/added.json', position: 0});
    modelsManager.submitEdit({action: 'remove', modelGroup: 'a', name: 'original'});
    const sentBeforeSave = sentMessages.length;
    modelsManager.saveEdits();
    if (failure === 'error') {
      modelsManager.render(models, editor, {...state, error: 'Cannot add the selected model'});
    } else if (failure === 'conflict') {
      modelsManager.render(models, {...editor, configurationId: 21}, state);
    } else if (failure === 'disconnect') {
      modelsManager.render(models, editor, null);
    } else {
      modelsManager.failSave('The server did not confirm the save.');
    }
    assert.equal(modelsManager.saveInProgress, false);
    assert.equal(modelsManager.editMode, false);
    assert.deepEqual(modelsManager.models, models);
    assert.deepEqual(sentMessages.slice(sentBeforeSave).filter(message => message.type === 'model_edit').length, 1, 'remaining edits must not be sent');
    assert.match(modelsManager.editNotice, /Save stopped:/);
  }
});

test('discarding add, replace and remove drafts never sends changes', () => {
  const models = [{name:'First', element_name:'first', modelGroup:'a'}, {name:'Second', element_name:'second', modelGroup:'a'}];
  modelsManager.render(models, {configurationId:30, modelGroups:[{id:'a'}], availableOpChains:[{name:'New',path:'/new.json'}]}, {state:'READY'});
  modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
  const before = sentMessages.length;
  modelsManager.submitEdit({action:'remove', modelGroup:'a', name:'missing'});
  modelsManager.submitEdit({action:'add', modelGroup:'a', path:'/new.json', position:-1});
  assert.deepEqual(modelsManager.models, models);
  assert.equal(modelsManager.draftEdits.length, 0);
  modelsManager.render(models, modelsManager.editor, {state:'READY', busy:true});
  assert.equal(modelsManager.editDisabledReason(), '', 'catalog refresh does not interrupt local drafting');
  modelsManager.submitEdit({action:'replace', modelGroup:'a', name:'first', path:'/new.json'});
  modelsManager.submitEdit({action:'remove', modelGroup:'a', name:'second'});
  modelsManager.submitEdit({action:'add', modelGroup:'a', path:'/new.json', position:1});
  assert.ok(modelsManager.models.every(model => model.active));
  assert.equal(modelsContainer.querySelector('.model-adaptive'), null);
  modelsManager.discardEdits();
  assert.equal(sentMessages.length,before + 1);
  assert.deepEqual(sentMessages.at(-1), {type: 'model_edit_session', active: false});
  assert.deepEqual(modelsManager.models,models);
});

test('a changed server configuration ID invalidates an unsaved draft without sending it', () => {
  const models = [{name:'First', element_name:'first', modelGroup:'a'}];
  const editor = {configurationId:40, modelGroups:[{id:'a'}]};
  modelsManager.render(models, editor, {state:'READY'});
  modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
  const before = sentMessages.length;
  modelsManager.submitEdit({action:'remove',modelGroup:'a',name:'first'});
  modelsManager.render(models,{...editor,configurationId:41},{state:'READY'});
  assert.equal(modelsManager.editMode,false);
  assert.deepEqual(modelsManager.models,models);
  assert.equal(sentMessages.length,before + 1);
  assert.deepEqual(sentMessages.at(-1), {type: 'model_edit_session', active: false});
});


test('dragging over either half of an Add control chooses the same insertion boundary', () => {
  const models = ['a', 'b', 'c'].map(name => ({name,element_name:name,modelGroup:'main'}));
  for (const y of [1,31]) {
    modelsManager.render(models,{configurationId:50,modelGroups:[{id:'main'}]},{state:'READY'});
    modelsManager.beginEditing();
  modelsManager.acceptEditSession({active: true});
    const divider = modelsManager.insertionTargets.get(JSON.stringify(['main',2]));
    modelsManager.draggedModel = {name:'a',modelGroup:'main',position:0};
    divider.dispatchEvent({type:'dragover',clientY:y,preventDefault(){},dataTransfer:{}});
    assert.equal(modelsManager.dropTarget,divider);
    assert.ok(divider.classList.contains('model-drop-target'));
    divider.dispatchEvent({type:'dragleave',relatedTarget:divider.children[0]});
    assert.equal(modelsManager.dropTarget,divider);
    const previousDivider = modelsManager.insertionTargets.get(JSON.stringify(['main',1]));
    previousDivider.dispatchEvent({type:'dragleave',relatedTarget:null});
    assert.equal(modelsManager.dropTarget,divider);
    divider.dispatchEvent({type:'dragleave',relatedTarget:null});
    assert.equal(modelsManager.dropTarget,null);
    divider.dispatchEvent({type:'dragover',clientY:y,preventDefault(){},dataTransfer:{}});
    divider.dispatchEvent({type:'drop',clientY:y,preventDefault(){}});
    assert.deepEqual(modelsManager.models.map(model=>model.element_name),['b','a','c']);
    assert.equal(divider.classList.contains('model-drop-target'),false);
    modelsManager.discardEdits();
  }
});


test('dependency tooltip follows the selected source and its activation state', () => {
  const payloadType = 'boxes';
  const face = {name:'Face', task:'Face detection', element_name:'face', active:true, providedOutputs:[{payloadType,producerId:'face/output'}]};
  const objects = {name:'Objects', task:'Object detection', element_name:'objects', active:true, providedOutputs:[{payloadType,producerId:'objects/output'}]};
  const consumer = {name:'Gaze', element_name:'gaze', requiredInputs:[]};
  const check = (producerId, expected) => {
    consumer.requiredInputs = [{consumerId:'crop',inputId:'input',payloadType,producerId}];
    modelsManager.render([face,objects,consumer], null, {state: 'PLAYING'});
    assert.equal(modelsContainer.children[2].querySelector('.model-dependency-info').getAttribute('aria-label'), `Depends on: ${expected}`);
  };
  check('face/output','Face detection');
  check('objects/output','Object detection');
  objects.active = false;
  check('objects/output','Object detection (off)');
  check('','No input connected');
  check('missing/output','Selected source unavailable');
});


test('dependency icon warns only for an enabled consumer with a selected disabled provider', () => {
  const source = {name:'Face',element_name:'face',active:false,providedOutputs:[{payloadType:'boxes',producerId:'face/output'}]};
  const consumer = {name:'Gaze',element_name:'gaze',active:true,requiredInputs:[{consumerId:'crop',inputId:'input',payloadType:'boxes',producerId:'face/output'}]};
  const warns = () => {
    modelsManager.render([source,consumer], null, {state: 'PLAYING'});
    return modelsContainer.children[1].querySelector('.model-dependency-info').classList.contains('model-dependency-warning');
  };
  assert.equal(warns(),true);
  consumer.active = false;
  assert.equal(warns(),false);
  consumer.active = true;
  source.active = true;
  assert.equal(warns(),false);
  source.active = false;
  consumer.requiredInputs[0].producerId = 'different/output';
  assert.equal(warns(),false);
});


test('dropdown updates dependency text and warning before any server report arrives', () => {
  const payloadType = 'boxes';
  const face = {name:'Face',element_name:'face',active:true,providedOutputs:[{payloadType,producerId:'face/output'}]};
  const objects = {name:'Objects',element_name:'objects',active:false,providedOutputs:[{payloadType,producerId:'objects/output'}]};
  const consumer = {name:'Gaze',element_name:'gaze',active:true,requiredInputs:[{consumerId:'crop',inputId:'input',payloadType,producerId:'face/output'}],availableInputs:[...face.providedOutputs,...objects.providedOutputs]};
  modelsManager.render([face,objects,consumer], null, {state: 'PLAYING'});
  const item = modelsContainer.children[2];
  const dropdown = item.querySelector('select');
  const info = item.querySelector('.model-dependency-info');
  dropdown.value = 'objects/output';
  dropdown.dispatchEvent({type:'change'});
  assert.equal(info.getAttribute('aria-label'),'Depends on: Objects (off)');
  assert.equal(info.classList.contains('model-dependency-warning'),true);
  dropdown.value = '';
  dropdown.dispatchEvent({type:'change'});
  assert.equal(info.getAttribute('aria-label'),'Depends on: No input connected');
  assert.equal(info.classList.contains('model-dependency-warning'),false);
});
