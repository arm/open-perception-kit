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

const { expect, test } = require('@playwright/test');
const { spawn } = require('node:child_process');
const { once } = require('node:events');

// A replacement worker starts a fresh pipeline after a test failure.
let stopPipeline;
test.beforeAll(async ({}, testInfo) => {
  testInfo.setTimeout(65000); // Allow the initial port probe and 60 seconds for startup.
  const url = new URL('/opk-config.js', testInfo.project.use.baseURL);
  const status = async () => {
    let response;
    try {
      response = await fetch(url, {redirect: 'manual', signal: AbortSignal.timeout(2000)});
    } catch (error) {
      // A published Docker port can reset the connection until OPK is listening.
      return ['ECONNREFUSED', 'ECONNRESET', 'UND_ERR_SOCKET'].includes(error.cause?.code) ? 0 : null;
    }
    await response.body?.cancel();
    return response.status;
  };
  expect(await status(), 'Smoke port unavailable or already in use').toBe(0);
  const pipeline = spawn('python3', ['server.py'], {
    cwd: __dirname,
    env: {...process.env, OPK_CONTAINER_NAME: testInfo.project.metadata.container || ''},
    detached: true, // Let stdin EOF drive shutdown even when Ctrl+C reaches the worker.
    stdio: ['pipe', 'inherit', 'inherit'],
  });
  const closed = once(pipeline, 'close');
  stopPipeline = async () => {
    pipeline.stdin.end();
    await closed;
  };
  await Promise.race([
    expect.poll(status, {timeout: 60000}).toBe(200),
    closed.then(([code, signal]) => { throw new Error(`Smoke pipeline exited (${code ?? signal})`); }),
  ]);
});

test.afterAll(async () => { await stopPipeline?.(); });

const MIN_OBSERVED_FRAMES = 3;
const MIN_FRAMES_DURING_ICE_SETUP = 10;
const NORMAL_WEBSOCKET_CLOSE = 1000;

test.describe('ROI editor', () => {
  test.use({deviceScaleFactor: 2});

  test('controlled source geometry, pointer cancellation, shared mirror and stale readback fail closed', async ({page}) => {
    const target = {port: 'roi', elementPath: ['right', 'same']};
    const port = {port: 'roi', supported: true, version: '1.0.0', target, configurationId: 1,
      value: {x: 16, y: 12, width: 33, height: 23, units: 'pixels'}, source: {available: true, width: 65, height: 47},
      outputIdentity: {producerId: 'same', inferId: 'R'}};
    const leftPort = {...port, target: {port: 'roi', elementPath: ['left', 'same']},
      value: {x: 5, y: 6, width: 15, height: 8, units: 'pixels'}, outputIdentity: {producerId: 'same', inferId: 'L'}};
    const selectedPort = request => request.target.elementPath[0] === 'left' ? leftPort : port;
    let control, holdReads = false, held = null, rejectSet = false, holdSets = false;
    const requests = [], heldSets = [];
    const report = () => ({pipeline_state: {state: 'PAUSED', playing: false, pending: '', busy: false},
      model_editor: {modelGroups: [], configurationId: port.configurationId}, control: {pipelineInputVersion: '1.0.0'},
      models: [{name: 'Same label', element_name: 'same', inputPorts: [leftPort]},
        {name: 'Same label', element_name: 'same', inputPorts: [port]}]});
    const reply = request => ({type: 'pipeline_input_result', version: '1.0.0', requestId: request.requestId,
      target: request.target, operation: request.operation, configurationId: request.configurationId,
      status: request.operation === 'get' ? 'snapshot' : 'accepted', value: selectedPort(request).value,
      source: selectedPort(request).source, outputIdentity: selectedPort(request).outputIdentity});
    await page.routeWebSocket('**/ws', async ws => {
      if (new URL(ws.url()).port !== String(await page.evaluate(() => window.OPK_CONFIG.ctrlPort))) return;
      control = ws;
      ws.onMessage(raw => {
        const request = JSON.parse(raw);
        if (request.type !== 'pipeline_input') return;
        requests.push(request);
        if (request.operation === 'get' && holdReads) { held = request; return; }
        if (request.operation === 'set' && holdSets) { heldSets.push(request); return; }
        if (request.operation === 'set' && rejectSet) {
          const {value, source, outputIdentity, ...response} = reply(request);
          ws.send(JSON.stringify({...response, status: 'rejected', error: {code: 'invalid-value', message: 'Fixture rejection'}}));
          return;
        }
        if (request.operation === 'set') selectedPort(request).value = request.value;
        ws.send(JSON.stringify(reply(request)));
        ws.send(JSON.stringify(report()));
      });
      ws.send(JSON.stringify(report()));
    });
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    const emit = () => page.evaluate(({source, identity}) => {
      const video = document.getElementById('video');
      Object.defineProperties(video, {videoWidth: {configurable: true, value: 200}, videoHeight: {configurable: true, value: 100},
        readyState: {configurable: true, value: 2}});
      const frame = {layers: [
        {payloadType: 'FrameContext', detections: [{type: 'VideoFrame', data: {uuid: '99', originalWidth: 999, originalHeight: 999}}]},
        {payloadType: 'FrameContext', detections: [{type: 'VideoFrame', data: {uuid: '7', originalWidth: source.width, originalHeight: source.height}}]},
        {payloadType: 'InferenceRegion', inferElementId: identity.inferId,
          producer: {instanceId: identity.producerId, component: 'gstreamer/opkinfer'}, detections: [{type: 'InferenceRegion',
            data: {spatialValid: true, explicitlyConfigured: true, frameId: '7', frameWidth: source.width, frameHeight: source.height,
              x: 1, y: 2, width: 20, height: 10}}]},
        {payloadType: 'InferenceRegion', inferElementId: 'L', producer: {instanceId: 'same', component: 'gstreamer/opkinfer'},
          detections: [{type: 'InferenceRegion', data: {spatialValid: true, explicitlyConfigured: true, frameId: '7',
            frameWidth: source.width, frameHeight: source.height, x: 5, y: 6, width: 15, height: 8}}]},
      ]};
      window.dispatchEvent(new CustomEvent('video-frame-results', {detail: frame}));
    }, {source: port.source, identity: port.outputIdentity});
    await emit();
    const button = page.getByLabel(/Region of interest for.*\["right","same"\]/);
    const rightSection = button.locator('..');
    await button.click();
    const panel = page.locator('#roiEditor'), canvas = page.locator('#roiEditCanvas');
    await expect(rightSection.locator('#roiEditor')).toBeVisible();
    await expect(page.locator('.model-roi')).toHaveCount(2);
    const stageColors = await page.locator('.model-roi').evaluateAll(nodes => nodes.map(node => node.style.getPropertyValue('--roi-color')));
    expect(new Set(stageColors).size).toBe(2);
    await expect(panel.locator('#roiReset')).toBeDisabled();
    await expect(canvas).toBeHidden();
    await page.locator('#roiEditEnabled').check();
    await expect(panel.locator('#roiReset')).toBeEnabled();
    expect(requests[0].target).toEqual(target);
    await expect(canvas).toBeVisible();
    const outlinePixels = () => page.locator('#clientOsdCanvas').evaluate(canvas => {
      const data = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
      return data.reduce((count, value, index) => count + (index % 4 === 3 && value > 0 ? 1 : 0), 0);
    });
    const colorPixels = (selector, color) => page.locator(selector).evaluate((canvas, color) => {
      const rgb = color.slice(1).match(/../g).map(value => parseInt(value, 16));
      const data = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
      let count = 0;
      for (let index = 0; index < data.length; index += 4) {
        if (data[index] === rgb[0] && data[index + 1] === rgb[1] && data[index + 2] === rgb[2] && data[index + 3]) count++;
      }
      return count;
    }, color);
    await expect.poll(() => colorPixels('#roiEditCanvas', stageColors[1])).toBeGreaterThan(0);
    await expect.poll(() => colorPixels('#clientOsdCanvas', stageColors[0])).toBeGreaterThan(0);
    await expect.poll(() => colorPixels('#clientOsdCanvas', stageColors[1])).toBe(0);
    const otherStageOutline = await outlinePixels();
    expect(otherStageOutline).toBeGreaterThan(0);
    await button.focus();
    await page.keyboard.press('Enter');
    await expect(rightSection).toHaveJSProperty('open', false);
    await expect(canvas).toBeVisible();
    await expect.poll(outlinePixels).toBeGreaterThan(otherStageOutline);
    await page.keyboard.press('Enter');
    await expect(rightSection).toHaveJSProperty('open', true);
    await expect(canvas).toBeVisible();
    await expect(button).toHaveAttribute('title', '["right","same"]');
    await expect(panel.locator('#roiX')).toBeHidden();
    await panel.locator('#roiCoordinates > summary').focus();
    await page.keyboard.press('Enter');
    await expect(panel.locator('#roiX')).toBeVisible();
    const position = async (x, y) => {
      const bounds = await canvas.boundingBox();
      const width = Math.min(bounds.width, bounds.height * 2), height = width / 2;
      return {x: bounds.x + (bounds.width - width) / 2 + x * width, y: bounds.y + (bounds.height - height) / 2 + y * height};
    };
    let start = await position(.5, .5), end = await position(.61, .6);
    await page.mouse.move(start.x, start.y); await page.mouse.down(); await page.mouse.move(end.x, end.y, {steps: 4});
    await expect(panel.locator('#roiX')).toHaveValue('23');
    await expect(panel.locator('#roiY')).toHaveValue('17');
    expect(requests.filter(request => request.operation === 'set')).toHaveLength(0);
    await page.mouse.up();
    await expect(panel.locator('#roiStatus')).toHaveText('');
    expect(port.value).toEqual({x: 23, y: 17, width: 33, height: 23, units: 'pixels'});
    expect(requests.filter(request => request.operation === 'set')).toHaveLength(1);

    // Outside-canvas drag remains captured and bounded, and pointercancel discards that gesture.
    const before = await panel.locator('#roiWidth').inputValue();
    start = await position(.6, .6);
    await page.mouse.move(start.x, start.y); await page.mouse.down();
    const bounds = await canvas.boundingBox();
    await page.mouse.move(bounds.x + bounds.width + 100, bounds.y + bounds.height + 100);
    expect(await canvas.evaluate(element => element.hasPointerCapture(1))).toBe(true);
    for (const type of ['pointercancel', 'lostpointercapture']) await canvas.dispatchEvent(type, {pointerId: 2});
    expect(await canvas.evaluate(element => element.hasPointerCapture(1))).toBe(true);
    await canvas.dispatchEvent('pointercancel', {pointerId: 1}); await page.mouse.up();
    await expect(panel.locator('#roiWidth')).toHaveValue(before);
    await expect(panel.locator('#roiX')).toHaveValue('23');
    expect(await canvas.evaluate(element => element.hasPointerCapture(1))).toBe(false);
    expect(requests.filter(request => request.operation === 'set')).toHaveLength(1);

    // Losing the displayed match immediately before release must cancel without waiting for RAF.
    start = await position(.6, .6); end = await position(.65, .65);
    await page.mouse.move(start.x, start.y); await page.mouse.down(); await page.mouse.move(end.x, end.y);
    await canvas.evaluate(element => {
      window.dispatchEvent(new CustomEvent('video-frame-results', {detail: null}));
      element.dispatchEvent(new PointerEvent('pointerup', {pointerId: 1, button: 0, bubbles: true}));
    });
    await page.mouse.up();
    await expect(panel.locator('#roiX')).toHaveValue('23');
    expect(requests.filter(request => request.operation === 'set')).toHaveLength(1);
    await emit();

    // A second client's same-revision report never overwrites an active draft or its input node.
    await panel.locator('#roiWidth').fill('10'); await panel.locator('#roiWidth').focus();
    await panel.locator('#roiWidth').evaluate(node => { window.originalRoiWidth = node; });
    const reordered = report(); reordered.models.reverse();
    control.send(JSON.stringify(reordered));
    await expect(page.locator('.model-roi-summary').first()).toHaveAttribute('title', '["right","same"]');
    await expect(panel.locator('#roiWidth')).toHaveValue('10');
    await expect(panel.locator('#roiWidth')).toBeFocused();
    expect(await panel.locator('#roiWidth').evaluate(node => node === window.originalRoiWidth)).toBe(true);
    port.value = {x: 1, y: 2, width: 20, height: 10, units: 'pixels'};
    for (let index = 0; index < 25; index++) control.send(JSON.stringify(report()));
    await expect(panel.locator('#roiWidth')).toHaveValue('10'); await expect(panel.locator('#roiWidth')).toBeFocused();
    expect(await page.locator('.model-roi').evaluateAll(nodes => nodes.map(node => node.style.getPropertyValue('--roi-color')))).toEqual(stageColors);
    await expect(panel.locator('#roiReportNotice')).toContainText('another client');
    rejectSet = true;
    await panel.locator('#roiWidth').press('Enter');
    await expect(panel.locator('#roiError')).toHaveText('Fixture rejection');
    await expect(panel.locator('#roiWidth')).toHaveValue('20');
    expect(port.value.width).toBe(20);
    rejectSet = false;

    // A late acknowledgement cannot replace newer fields; completed edits serialize.
    holdSets = true;
    await panel.locator('#roiWidth').fill('17');
    await panel.locator('#roiWidth').press('Enter');
    await expect.poll(() => heldSets.length).toBe(1);
    await panel.locator('#roiHeight').fill('9');
    await panel.locator('#roiHeight').press('Enter');
    expect(heldSets).toHaveLength(1);
    holdSets = false;
    port.value = heldSets[0].value;
    control.send(JSON.stringify(reply(heldSets[0])));
    await expect.poll(() => port.value.height).toBe(9);
    await expect(panel.locator('#roiWidth')).toHaveValue('17');
    await expect(panel.locator('#roiHeight')).toHaveValue('9');
    await expect(panel.locator('#roiHeight')).toBeFocused();

    // Reset supersedes a crop still in flight, even when the last accepted state was full frame.
    await panel.locator('#roiReset').click();
    await expect.poll(() => port.value).toBeNull();
    holdSets = true;
    await panel.locator('#roiWidth').fill('40');
    await panel.locator('#roiWidth').press('Enter');
    await expect.poll(() => heldSets.length).toBe(2);
    await panel.locator('#roiReset').click();
    holdSets = false;
    port.value = heldSets[1].value;
    control.send(JSON.stringify(reply(heldSets[1])));
    await expect.poll(() => port.value).toBeNull();
    await expect(panel.locator('#roiWidth')).toHaveValue('65');
    await expect(panel.locator('#roiHeight')).toHaveValue('47');

    // Idle fields follow another client's settings through fresh readback.
    port.value = {x: 1, y: 2, width: 20, height: 10, units: 'pixels'};
    control.send(JSON.stringify(report()));
    await expect(panel.locator('#roiWidth')).toHaveValue('20');
    await expect(panel.locator('#roiHeight')).toHaveValue('10');

    // Returning an unfinished edit to its old value must perform the deferred GET.
    const setsBeforeRefresh = requests.filter(request => request.operation === 'set').length;
    await panel.locator('#roiWidth').fill('18');
    port.value = {...port.value, width: 19}; control.send(JSON.stringify(report()));
    await expect(panel.locator('#roiReportNotice')).toContainText('another client');
    await panel.locator('#roiWidth').fill('20');
    await expect(panel.locator('#roiWidth')).toHaveValue('19');
    await expect(panel.locator('#roiReportNotice')).toHaveText('');
    expect(requests.filter(request => request.operation === 'set')).toHaveLength(setsBeforeRefresh);
    port.value = {...port.value, width: 20}; control.send(JSON.stringify(report()));
    await expect(panel.locator('#roiWidth')).toHaveValue('20');

    // New source dimensions/configuration invalidate even an actively captured gesture.
    start = await position(11/65, 7/47);
    await page.mouse.move(start.x, start.y); await page.mouse.down();
    holdReads = true;
    port.configurationId++; port.source = {available: true, width: 80, height: 60};
    leftPort.configurationId = port.configurationId; leftPort.source = port.source;
    control.send(JSON.stringify(report()));
    await expect.poll(() => held?.configurationId).toBe(2);
    await expect(panel.locator('#roiX')).toBeDisabled();
    expect(await canvas.evaluate(element => element.hasPointerCapture(1))).toBe(false);
    await page.mouse.up();
    control.send(JSON.stringify(reply(requests[0]))); // Late old request cannot enable the new editor.
    await expect(panel.locator('#roiX')).toBeDisabled();
    control.send(JSON.stringify(reply(held))); holdReads = false;
    await expect(panel.locator('#roiX')).toHaveValue('1');
    await expect(panel.locator('#roiReset')).toBeEnabled();
    await expect(canvas).toBeHidden(); // The old displayed dimensions are still 65 × 47.
    await emit(); await expect(canvas).toBeVisible();

    await panel.locator('#roiReset').click();
    await expect(panel.locator('#roiWidth')).toHaveValue('80');
    await expect(panel.locator('#roiStatus')).toHaveText('');
    await page.locator('.video-wrapper').evaluate(element => { element.style.transform = 'scaleX(-1)'; });
    start = await position(.001, .999); end = await position(.4, .5);
    await page.mouse.move(start.x, start.y); await page.mouse.down(); await page.mouse.move(end.x, end.y, {steps: 4}); await page.mouse.up();
    await expect(panel.locator('#roiX')).toHaveValue('0');
    await expect(panel.locator('#roiWidth')).toHaveValue('48');
    await expect(panel.locator('#roiHeight')).toHaveValue('30');
    await page.locator('.video-wrapper').evaluate(element => { element.style.transform = 'rotate(5deg)'; });
    await expect(canvas).toBeHidden();
    await expect(panel.locator('#roiX')).toBeEnabled(); // Numeric editing is independent of pointer layout.
    await page.locator('.video-wrapper').evaluate(element => { element.style.transform = ''; });
    await canvas.evaluate(element => { element.style.scale = '-1 1'; });
    await expect(canvas).toBeHidden();
    await canvas.evaluate(element => { element.style.scale = ''; });
    await expect(canvas).toBeVisible();
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    await page.locator('#addOverlayBtn').click();
    await page.keyboard.press('Escape');
    await expect(page.locator('#overlayDialog')).not.toBeVisible();
    await expect(panel).toBeVisible();
    const rightValue = structuredClone(port.value);
    expect(leftPort.value).toEqual({x: 5, y: 6, width: 15, height: 8, units: 'pixels'});
    await button.click();
    held = null; holdReads = true;
    await button.click();
    await expect.poll(() => held?.target.elementPath[0]).toBe('right');
    const retiredRead = held;
    holdReads = false;
    const leftButton = page.getByLabel(/Region of interest for.*\["left","same"\]/);
    const leftSection = leftButton.locator('..');
    await leftButton.click();
    await expect(panel.locator('#roiWidth')).toHaveValue('15');
    await expect(rightSection).toHaveJSProperty('open', false);
    await expect(leftSection.locator('#roiEditor')).toBeVisible();
    await expect(page.locator('.model-roi[open]')).toHaveCount(1);
    control.send(JSON.stringify(reply(retiredRead)));
    await expect(panel.locator('#roiWidth')).toHaveValue('15');
    await panel.locator('#roiWidth').fill('12');
    await panel.locator('#roiWidth').press('Enter');
    await expect.poll(() => leftPort.value.width).toBe(12);
    expect(port.value).toEqual(rightValue);
    await expect.poll(() => colorPixels('#roiEditCanvas', stageColors[0])).toBeGreaterThan(0);
    await expect.poll(() => colorPixels('#clientOsdCanvas', stageColors[1])).toBeGreaterThan(0);
    await panel.locator('#roiReset').click();
    await expect.poll(() => leftPort.value).toBeNull();
    expect(port.value).toEqual(rightValue);
    await page.screenshot({path: test.info().outputPath('roi-two-stages.png')});
    await leftButton.click();
    await expect(leftSection).toHaveJSProperty('open', false);
    await expect(canvas).toBeVisible();
    await expect(panel).toBeHidden();
    // Reproduce delayed native-details delivery: enabled/value checks can still see the old fields.
    await page.evaluate(() => {
      const dispatch = window.dispatchEvent.bind(window);
      window.roiDelayedToggles = 0;
      window.dispatchEvent = event => {
        if (event.type !== 'roi-editor-toggle') return dispatch(event);
        window.roiDelayedToggles++;
        setTimeout(() => dispatch(event), 120);
        return true;
      };
    });
    const readsBeforeReopen = requests.filter(request => request.operation === 'get').length;
    await leftButton.click();
    await expect(panel.locator('#roiWidth')).toHaveValue('80');
    await expect(panel.locator('#roiWidth')).toBeEnabled();
    // The real control-client disconnect notification precedes the rejected SET promise.
    holdSets = true;
    const writesBeforeDisconnect = requests.filter(request => request.operation === 'set').length;
    await panel.locator('#roiWidth').fill('50'); await panel.locator('#roiWidth').press('Enter');
    await expect.poll(() => requests.filter(request => request.operation === 'set').length).toBe(writesBeforeDisconnect + 1);
    expect(requests.filter(request => request.operation === 'get')).toHaveLength(readsBeforeReopen + 1);
    expect(await page.evaluate(() => window.roiDelayedToggles)).toBeGreaterThan(0);
    leftPort.value = heldSets.at(-1).value; // Applied, but its acknowledgement is lost.
    holdReads = true; held = null;
    await control.close({code: 1000, reason: 'test unacknowledged ROI'});
    await expect(panel.locator('#roiError')).toContainText('Outcome unknown');
    await expect.poll(() => held?.target.elementPath[0]).toBe('left');
    await expect(panel.locator('#roiError')).toContainText('Outcome unknown');
    holdSets = holdReads = false; control.send(JSON.stringify(reply(held)));
    await expect(panel.locator('#roiWidth')).toHaveValue('50');
    await expect(panel.locator('#roiError')).toBeHidden();
    expect(requests.filter(request => request.operation === 'set')).toHaveLength(writesBeforeDisconnect + 1);
    const removed = report(); removed.models = [removed.models[1]];
    control.send(JSON.stringify(removed));
    await expect(page.locator('.model-roi')).toHaveCount(1);
    await expect(page.locator('#roiEditorParking #roiEditor')).toHaveCount(1);
    await expect(panel).toBeHidden();
    await expect(canvas).toBeVisible();
  });

  test('global edit mode picks overlapping ROIs and cancels disabled or stale interactions', async ({page}) => {
    const ports = ['left', 'right'].map((name, index) => ({port: 'roi', supported: true, version: '1.0.0',
      target: {port: 'roi', elementPath: [name]}, configurationId: 1,
      value: {x: index ? 100 : 20, y: index ? 100 : 20, width: 180, height: 180, units: 'pixels'},
      source: {available: true, width: 320, height: 320}, outputIdentity: {producerId: name, inferId: name}}));
    const requests = [];
    let control, holdRead = false, heldRead = null;
    const report = () => ({pipeline_state: {state: 'PAUSED', pending: '', busy: false},
      control: {pipelineInputVersion: '1.0.0'}, model_editor: {modelGroups: [], configurationId: 1},
      models: ports.map(port => ({name: 'Detector', element_name: port.outputIdentity.producerId, inputPorts: [port]}))});
    const reply = request => {
      const port = ports.find(port => port.target.elementPath[0] === request.target.elementPath[0]);
      return {type: 'pipeline_input_result', version: '1.0.0', requestId: request.requestId, target: request.target,
        configurationId: 1, operation: request.operation, status: request.operation === 'get' ? 'snapshot' : 'accepted',
        value: port.value, source: port.source, outputIdentity: port.outputIdentity};
    };
    const emit = () => page.evaluate(ports => {
      Object.defineProperties(document.getElementById('video'), {
        videoWidth: {configurable: true, value: 320}, videoHeight: {configurable: true, value: 320}, readyState: {configurable: true, value: 2}});
      window.dispatchEvent(new CustomEvent('video-frame-results', {detail: {layers: ports.map(port => ({
        payloadType: 'InferenceRegion', inferElementId: port.outputIdentity.inferId,
        producer: {instanceId: port.outputIdentity.producerId, component: 'gstreamer/opkinfer'},
        detections: [{type: 'InferenceRegion', data: {...port.value, spatialValid: true, explicitlyConfigured: true,
          frameId: '7', frameWidth: 320, frameHeight: 320}}],
      }))}}));
    }, ports);
    await page.routeWebSocket('**/ws', async ws => {
      if (new URL(ws.url()).port !== String(await page.evaluate(() => window.OPK_CONFIG.ctrlPort))) return;
      control = ws;
      ws.onMessage(async raw => {
        const request = JSON.parse(raw);
        if (request.type !== 'pipeline_input') return;
        requests.push(request);
        if (holdRead && request.operation === 'get') { heldRead = request; return; }
        if (request.operation === 'set') ports.find(port => port.target.elementPath[0] === request.target.elementPath[0]).value = request.value;
        ws.send(JSON.stringify(reply(request))); ws.send(JSON.stringify(report()));
        if (request.operation === 'set') await emit();
      });
      ws.send(JSON.stringify(report()));
    });
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    await expect(page.locator('.model-roi')).toHaveCount(2);
    await emit();
    const canvas = page.locator('#roiEditCanvas'), picker = page.getByRole('menu', {name: 'Select ROI'});
    const toggle = page.getByRole('switch', {name: 'Edit ROIs'});
    const sets = () => requests.filter(request => request.operation === 'set');
    await expect(canvas).toBeHidden();
    await toggle.check();
    await expect(canvas).toBeVisible();
    expect(sets()).toHaveLength(0);
    const position = async (x, y) => {
      const bounds = await canvas.boundingBox(), size = Math.min(bounds.width, bounds.height);
      return {x: bounds.x + (bounds.width - size) / 2 + x * size / 320, y: bounds.y + (bounds.height - size) / 2 + y * size / 320};
    };
    const overlap = await position(150, 150);
    await page.mouse.click(overlap.x, overlap.y);
    await expect(picker).toBeVisible();
    await expect(picker.getByRole('menuitem')).toHaveText(['left', 'right']);
    await expect(picker.getByRole('menuitem', {name: 'left', exact: true})).toBeFocused();
    const colors = await page.locator('.model-roi').evaluateAll(nodes => nodes.map(node => node.style.getPropertyValue('--roi-color')));
    expect(await picker.getByRole('menuitem').evaluateAll(nodes => nodes.map(node => node.style.getPropertyValue('--roi-color')))).toEqual(colors);
    await page.screenshot({path: test.info().outputPath('roi-overlap-picker.png')});
    expect(sets()).toHaveLength(0);
    await page.keyboard.press('ArrowDown');
    await expect(picker.getByRole('menuitem', {name: 'right', exact: true})).toBeFocused();
    await page.keyboard.press('Enter');
    await expect(picker).toBeHidden();
    await expect(page.locator('#roiX')).toHaveValue('100');
    // Resizing must not consume the selection: subsequent overlapping interior drags still move this ROI.
    const corner = await position(100, 100), resized = await position(110, 110);
    await page.mouse.move(corner.x, corner.y); await page.mouse.down();
    await page.mouse.move(resized.x, resized.y, {steps: 4}); await page.mouse.up();
    await expect.poll(() => ports[1].value.width).toBe(170);
    expect(ports[1].value).toEqual({x: 110, y: 110, width: 170, height: 170, units: 'pixels'});
    const end = await position(160, 170);
    await page.mouse.move(overlap.x, overlap.y);
    await expect(canvas).toHaveCSS('cursor', 'move');
    await page.mouse.down();
    await page.mouse.move(end.x, end.y, {steps: 4}); await page.mouse.up();
    await expect.poll(() => ports[1].value.y).toBe(130);
    expect(ports[1].value).toEqual({x: 120, y: 130, width: 170, height: 170, units: 'pixels'});
    await expect(picker).toBeHidden();
    const movedAgain = await position(140, 140);
    await page.mouse.move(overlap.x, overlap.y); await page.mouse.down();
    await page.mouse.move(movedAgain.x, movedAgain.y, {steps: 4}); await page.mouse.up();
    await expect.poll(() => ports[1].value.y).toBe(120);
    expect(ports[1].value).toEqual({x: 110, y: 120, width: 170, height: 170, units: 'pixels'});
    expect(ports[0].value).toEqual({x: 20, y: 20, width: 180, height: 180, units: 'pixels'});
    const rightUpdates = sets().length;
    expect(rightUpdates).toBe(3);
    await page.mouse.click(overlap.x, overlap.y, {button: 'right'});
    await expect(picker).toBeVisible();
    await page.keyboard.press('Escape');
    await expect(picker).toBeHidden();
    await expect(page.locator('.model-roi[open]')).toHaveCount(1);
    await page.mouse.move(overlap.x, overlap.y);
    await expect(canvas).toHaveCSS('cursor', 'move');
    await page.mouse.click(overlap.x, overlap.y, {button: 'right'});
    await expect(picker).toBeVisible();
    await page.getByRole('heading', {name: 'Model selector', exact: true}).click();
    await expect(picker).toBeHidden();
    await expect(toggle).toBeChecked();
    await toggle.uncheck();
    await expect(canvas).toBeHidden();
    await expect(page.locator('#roiX')).toBeDisabled();
    await expect(page.locator('#roiReset')).toBeDisabled();
    expect(sets()).toHaveLength(rightUpdates);
    await toggle.check();
    await page.getByLabel(/Region of interest for.*\["right"\]/).click();
    await expect(page.locator('#roiEditor')).toBeHidden();
    await expect(canvas).toBeVisible();

    // Releasing before a fresh snapshot arrives selects, but never replays a delayed drag.
    holdRead = true;
    const start = await position(40, 40), finish = await position(50, 50);
    await page.mouse.move(start.x, start.y); await page.mouse.down();
    await expect.poll(() => heldRead?.target.elementPath[0]).toBe('left');
    await page.mouse.move(finish.x, finish.y); await page.mouse.up();
    holdRead = false; control.send(JSON.stringify(reply(heldRead)));
    await expect(page.locator('#roiX')).toHaveValue('20');
    expect(sets()).toHaveLength(rightUpdates);
    await page.getByLabel(/Region of interest for.*\["left"\]/).click();
    holdRead = true; heldRead = null;
    await page.mouse.move(start.x, start.y); await page.mouse.down();
    await expect.poll(() => heldRead?.target.elementPath[0]).toBe('left');
    await page.mouse.move(finish.x, finish.y, {steps: 4});
    holdRead = false; control.send(JSON.stringify(reply(heldRead)));
    await expect(page.locator('#roiX')).toHaveValue('30');
    expect(sets()).toHaveLength(rightUpdates);
    await page.mouse.up();
    await expect.poll(() => ports[0].value.x).toBe(30);
    expect(ports[1].value.x).toBe(110);
    expect(sets()).toHaveLength(rightUpdates + 1);

    // Disabling editing in the middle of a drag cancels it without changing either runtime ROI.
    await page.mouse.move(finish.x, finish.y); await page.mouse.down();
    const cancelled = await position(70, 70);
    await page.mouse.move(cancelled.x, cancelled.y, {steps: 4});
    await toggle.evaluate(node => { node.checked = false; node.dispatchEvent(new Event('change', {bubbles: true})); });
    await page.mouse.up();
    await expect(canvas).toBeHidden();
    await expect(page.locator('#roiX')).toHaveValue('30');
    expect(sets()).toHaveLength(rightUpdates + 1);
    await toggle.check();
    await expect(canvas).toBeVisible();
    await page.mouse.click(overlap.x, overlap.y);
    await expect(picker).toBeVisible();
    ports[1].supported = false;
    control.send(JSON.stringify(report()));
    await expect(picker).toBeHidden();
    expect(sets()).toHaveLength(rightUpdates + 1);
  });

  test('live pixel readback, automatic edits, reset and lifecycle never replay runtime writes', async ({page}) => {
    test.setTimeout(120000);
    await page.addInitScript(() => {
      if (!localStorage.getItem('opk-overlays:v3')) localStorage.setItem('opk-overlays:v3', JSON.stringify({version: 3, overlays: []}));
      const Native = window.WebSocket;
      window.roiNativeSocket = Native;
      window.roiRequests = [];
      window.roiControlSockets = [];
      window.roiFrameCount = 0;
      window.WebSocket = class extends Native {
        constructor(...args) {
          super(...args);
          if (new URL(args[0]).port === String(window.OPK_CONFIG.ctrlPort)) {
            window.roiControlSockets.push(this);
            this.addEventListener('message', event => {
              const message = JSON.parse(event.data);
              if (message.pipeline_state) window.roiReport = message;
            });
          }
        }
        send(data) {
          const message = JSON.parse(data);
          if (message.type === 'pipeline_input') window.roiRequests.push(message);
          super.send(data);
        }
      };
      window.addEventListener('video-frame-results', event => {
        window.roiLastFrameTime = performance.now();
        const identity = window.roiReport?.models?.flatMap(model => model.inputPorts || [])
          .find(port => port.supported && port.port === 'roi')?.outputIdentity;
        const layer = identity && event.detail?.layers.find(layer => layer.payloadType === 'InferenceRegion'
          && layer.producer?.instanceId === identity.producerId && layer.inferElementId === identity.inferId);
        const region = layer?.detections[0]?.data;
        window.roiLastFrameMatched = Boolean(region?.spatialValid);
        if (window.roiLastFrameMatched) { window.roiFrameCount++; window.roiFrame = region; }
      });
    });
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    await expect.poll(() => page.evaluate(() => window.roiFrameCount)).toBeGreaterThan(3);
    await expect.poll(() => page.locator('#video').evaluate(video => video.videoWidth)).toBe(320);
    const panel = page.locator('#roiEditor');
    const summary = page.locator('.model-roi-summary');
    const section = summary.locator('..');
    const open = async () => {
      if (!await section.evaluate(element => element.open)) await summary.click();
      if (!await panel.locator('#roiCoordinates').evaluate(element => element.open)) {
        await panel.locator('#roiCoordinates > summary').click();
      }
    };
    const sets = () => page.evaluate(() => window.roiRequests.filter(request => request.operation === 'set').length);
    const runtime = async () => {
      await expect.poll(() => page.evaluate(() => Boolean(window.roiReport?.models?.some(model =>
        model.inputPorts?.some(port => port.supported && port.port === 'roi'))))).toBe(true);
      return page.evaluate(() => new Promise((resolve, reject) => {
        const port = window.roiReport.models.flatMap(model => model.inputPorts || []).find(port => port.supported && port.port === 'roi');
        const socket = new window.roiNativeSocket(`ws://${window.location.hostname}:${window.OPK_CONFIG.ctrlPort}/ws`);
        const timeout = setTimeout(() => { socket.close(); reject(new Error('Runtime GET timed out')); }, 10000);
        socket.onopen = () => socket.send(JSON.stringify({type: 'pipeline_input', version: '1.0.0', requestId: 'browser-oracle',
          operation: 'get', target: port.target, configurationId: port.configurationId}));
        socket.onmessage = event => {
          const result = JSON.parse(event.data);
          if (result.type !== 'pipeline_input_result' || result.requestId !== 'browser-oracle') return;
          clearTimeout(timeout); socket.close(); resolve(result);
        };
        socket.onerror = () => { clearTimeout(timeout); socket.close(); reject(new Error('Runtime oracle disconnected')); };
      }));
    };
    const initial = await runtime();
    expect(initial.status).toBe('snapshot');
    // OPK_SMOKE_ROI supplies a real startup property, not a browser SET.
    const configured = JSON.parse(process.env.OPK_SMOKE_ROI || 'null');
    const canonical = value => {
      if (value?.units !== 'normalized') return value;
      const {units, ...rectangle} = value;
      return rectangle;
    };
    expect(canonical(initial.value)).toEqual(canonical(configured));
    const startupPixels = configured === null ? {x: 0, y: 0, width: initial.source.width, height: initial.source.height}
      : configured.units === 'pixels' ? configured : {
        x: Math.round(configured.x * initial.source.width), y: Math.round(configured.y * initial.source.height),
        width: Math.round((configured.x + configured.width) * initial.source.width) - Math.round(configured.x * initial.source.width),
        height: Math.round((configured.y + configured.height) * initial.source.height) - Math.round(configured.y * initial.source.height),
      };
    await expect.poll(() => page.locator('#clientOsdCanvas').evaluate(canvas =>
      canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data.some((value, index) => index % 4 === 3 && value > 0))).toBe(true);
    await expect(page.locator('#roiEditCanvas')).toBeHidden();
    await page.locator('#roiEditEnabled').check();
    await open();
    await expect(panel.locator('#roiReset')).toBeEnabled();
    for (const key of ['x', 'y', 'width', 'height']) {
      await expect(panel.locator(`#roi${key[0].toUpperCase()}${key.slice(1)}`)).toHaveValue(String(startupPixels[key]));
    }
    expect(await sets()).toBe(0);
    await panel.locator('#roiX').fill(String(initial.source.width));
    await panel.locator('#roiX').press('Enter');
    await expect(panel.locator('#roiXError')).toContainText('Coordinate must be inside');
    await expect(panel.locator('#roiX')).toHaveAttribute('aria-invalid', 'true');
    expect((await runtime()).value).toEqual(initial.value);
    await summary.click();
    await expect(section).toHaveJSProperty('open', false);
    await expect(summary).toBeFocused();
    await open();
    await expect(panel.locator('#roiReset')).toBeEnabled();
    expect(await sets()).toBe(0);
    await expect.poll(() => page.locator('#roiEditCanvas').evaluate(canvas =>
      canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data.some((value, index) => index % 4 === 3 && value > 0))).toBe(true);
    // Only one rectangle is drawn while editing, without changing the saved overlay.
    await expect.poll(() => page.locator('#clientOsdCanvas').evaluate(canvas =>
      canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data.every((value, index) => index % 4 !== 3 || value === 0))).toBe(true);
    // The edit sequence below starts from full frame, independently of the startup crop's origin/size.
    await panel.locator('#roiReset').click();
    await expect.poll(async () => (await runtime()).value).toBeNull();
    await expect(panel.locator('#roiX')).toHaveValue('0');
    await expect(panel.locator('#roiY')).toHaveValue('0');
    await expect(panel.locator('#roiWidth')).toHaveValue(String(initial.source.width));
    await expect(panel.locator('#roiHeight')).toHaveValue(String(initial.source.height));
    for (const [key, value] of [['Width', 128], ['Height', 96], ['X', 32], ['Y', 16]]) {
      await panel.locator(`#roi${key}`).fill(String(value));
      await panel.locator(`#roi${key}`).press('Enter');
      await expect.poll(async () => (await runtime()).value[key.toLowerCase()]).toBe(value);
    }
    await panel.locator('#roiX').focus();
    await runtime(); // Real status reports must not replace focused controls or draft text.
    await expect(panel.locator('#roiX')).toBeFocused();
    await expect(panel.locator('#roiWidth')).toHaveValue('128');
    await expect(panel.locator('#roiStatus')).toHaveText('');
    expect((await runtime()).value).toEqual({x: 32, y: 16, width: 128, height: 96, units: 'pixels'});
    await expect.poll(() => page.evaluate(() => [window.roiFrame.x, window.roiFrame.y, window.roiFrame.width, window.roiFrame.height]))
      .toEqual([32, 16, 128, 96]);
    const numericSets = await sets();
    expect(numericSets).toBeGreaterThan(0);
    expect(await page.evaluate(() => window.roiRequests.find(request => request.operation === 'set' && request.value !== null).expectedSource))
      .toEqual({width: 320, height: 320});

    // Pausing keeps the actual last decoded image, not a hidden video behind an older screenshot.
    const canvas = page.locator('#roiEditCanvas');
    const status = page.locator('#pipelineStatus');
    for (let attempt = 1; attempt <= 3; attempt++) {
      await page.getByRole('button', {name: 'Pause pipeline', exact: true}).click();
      await expect(status).toHaveText('Paused');
      // Chromium can present buffered frames after the server acknowledges Pause.
      const frame = await page.waitForFunction(lastAttempt => {
        if (performance.now() - window.roiLastFrameTime <= 500) return false;
        if (window.roiLastFrameMatched) return 'matched';
        return lastAttempt ? false : 'unmatched';
      }, attempt === 3, {timeout: 30000});
      if (await frame.jsonValue() === 'matched') break;
      // A final video frame without matching metadata is intentionally not editable.
      await page.getByRole('button', {name: 'Play pipeline', exact: true}).click();
      await expect(status).toHaveText('Running');
      await expect.poll(() => page.evaluate(() => window.roiLastFrameMatched)).toBe(true);
    }
    await expect(canvas).toBeVisible();
    await expect(panel.locator('#roiReset')).toBeEnabled();
    expect(await page.locator('.video-wrapper').evaluate(element => getComputedStyle(element, '::before').opacity)).toBe('0');
    const draw = async (from, to) => {
      const box = await canvas.boundingBox();
      const fit = Math.min(box.width, box.height);
      const x = box.x + (box.width - fit) / 2, y = box.y + (box.height - fit) / 2;
      await page.mouse.move(x + from[0] * fit, y + from[1] * fit);
      await page.mouse.down();
      await page.mouse.move(x + to[0] * fit, y + to[1] * fit, {steps: 5});
      await page.mouse.up();
    };
    await draw([.3, .2], [.4, .3]);
    await expect(panel.locator('#roiX')).toHaveValue('64');
    await expect(panel.locator('#roiY')).toHaveValue('48');
    await expect.poll(async () => (await runtime()).value.x).toBe(64);
    await draw([.6, .45], [.8, .7]);
    await expect(panel.locator('#roiWidth')).toHaveValue('192');
    await expect(panel.locator('#roiHeight')).toHaveValue('176');
    await expect.poll(async () => (await runtime()).value.height).toBe(176);
    expect(await sets()).toBe(numericSets + 2, 'each completed gesture sends one update');
    await panel.locator('#roiCoordinates > summary').click();
    await expect(panel.locator('#roiX')).toBeHidden();
    for (const theme of ['light', 'dark']) {
      await page.emulateMedia({colorScheme: theme});
      expect(await panel.evaluate(element => element.scrollWidth <= element.clientWidth)).toBe(true);
      await page.screenshot({path: test.info().outputPath(`roi-editor-${theme}.png`)});
    }
    await panel.locator('#roiCoordinates > summary').click();
    await panel.locator('#roiWidth').fill('0'); // Escape discards this unfinished invalid edit.
    await page.keyboard.press('Escape');
    await expect(section).toHaveJSProperty('open', false);
    await expect(summary).toBeFocused();
    expect((await runtime()).value).toEqual({x: 64, y: 48, width: 192, height: 176, units: 'pixels'});
    const displayedBeforeApply = await page.evaluate(() => [window.roiFrame.x, window.roiFrame.width]);
    const outline = () => page.locator('#clientOsdCanvas').evaluate(canvas => {
      const data = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
      let count = 0, signature = 0;
      for (let index = 3; index < data.length; index += 4) if (data[index]) { count++; signature += index * data[index]; }
      return [count, signature];
    });
    const outlineBeforeApply = await outline();
    expect(outlineBeforeApply[0]).toBeGreaterThan(0);
    await open();
    await expect(panel.locator('#roiReset')).toBeEnabled();
    await panel.locator('#roiReset').click();
    await expect(panel.locator('#roiStatus')).toHaveText('');
    expect((await runtime()).value).toBeNull();
    await expect(panel.locator('#roiX')).toHaveValue('0');
    await expect(panel.locator('#roiY')).toHaveValue('0');
    await expect(panel.locator('#roiWidth')).toHaveValue('320');
    await expect(panel.locator('#roiHeight')).toHaveValue('320');
    expect(await page.evaluate(() => [window.roiFrame.x, window.roiFrame.width])).toEqual(displayedBeforeApply);
    await summary.click();
    await expect.poll(outline).toEqual(outlineBeforeApply); // Paused acceptance cannot redraw effective metadata.
    await page.getByRole('button', {name: 'Play pipeline', exact: true}).click();
    await expect.poll(() => page.evaluate(() => window.roiFrame.explicitlyConfigured)).toBe(false);
    await expect.poll(() => page.evaluate(() => window.roiFrame.width)).toBe(320);
    const committedSets = await sets();
    await open();
    await summary.click();
    await expect(page.locator('#roiEditCanvas')).toBeVisible();
    await expect.poll(() => page.locator('#clientOsdCanvas').evaluate(canvas =>
      canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data.some((value, index) => index % 4 === 3 && value > 0))).toBe(true);
    expect(await sets()).toBe(committedSets);

    await open();
    await panel.locator('#roiWidth').fill('25');
    await page.evaluate(() => window.roiControlSockets.at(-1).close(1000, 'test reconnect'));
    await expect(panel.locator('#roiX')).toBeDisabled();
    await expect(panel.locator('#roiReset')).toBeEnabled();
    await expect(panel.locator('#roiWidth')).toHaveValue('320');
    expect(await sets()).toBe(committedSets);
    await page.getByRole('button', {name: 'Stop pipeline', exact: true}).click();
    await expect(page.locator('#pipelineStatus')).toHaveText('Stopped');
    await expect(panel.locator('#roiX')).toBeDisabled();
    await expect(panel.locator('#roiStatus')).toContainText('Waiting for video');
    await page.getByRole('button', {name: 'Play pipeline', exact: true}).click();
    await expect(panel.locator('#roiReset')).toBeEnabled();
    expect(await sets()).toBe(committedSets);
    await page.reload({waitUntil: 'domcontentloaded'});
    await expect(page.locator('#roiEditEnabled')).not.toBeChecked();
    await page.locator('#roiEditEnabled').check();
    await open();
    await expect(panel.locator('#roiReset')).toBeEnabled();
    expect(await sets()).toBe(0, 'reload never replays a persisted ROI write');
    expect((await runtime()).value).toBeNull();
    expect(await page.evaluate(() => Object.keys(localStorage).filter(key => /roi/i.test(key)))).toEqual([]);
    await expect.poll(() => page.evaluate(() => window.roiFrameCount)).toBeGreaterThan(1);
    await page.screenshot({path: test.info().outputPath('roi-editor.png')});
  });
});

// These transport assertions apply to real connections, not the UI fixtures below.
test.describe('live WebRTC', () => {
test.beforeEach(async ({ page }) => {
  await page.addInitScript(() => {
    const NativeWebSocket = window.WebSocket;
    window.smokeWebSockets = [];
    window.WebSocket = class extends NativeWebSocket {
      constructor(...args) {
        super(...args);
        const closed = new Promise((resolve) => {
          this.addEventListener('close', (event) => {
            resolve({ code: event.code, wasClean: event.wasClean });
          }, { once: true });
        });
        window.smokeWebSockets.push({ socket: this, closed });
      }
    };
  });
});

test.afterEach(async ({ page }) => {
  // Finish close handshakes before disposing the browser context and its TCP connections.
  const closedSockets = await page.evaluate((closeCode) =>
    Promise.all(window.smokeWebSockets.map(({ socket, closed }) => {
      if (socket.readyState !== WebSocket.CLOSED) socket.close(closeCode);
      return closed;
    })), NORMAL_WEBSOCKET_CLOSE);
  expect(closedSockets.length).toBeGreaterThan(0);
  for (const closed of closedSockets) {
    expect(closed).toEqual({ code: NORMAL_WEBSOCKET_CLOSE, wasClean: true });
  }
});

test('quick-start plays video and displays an object detection', async ({ page }) => {
  let dropFrameMetadata = false;
  let holdIceCandidates = true;
  let answerReceived = false;
  let framesDuringIceSetup = 0;
  let metadataBeforeIce = 0;
  const pendingCandidates = [];
  await page.routeWebSocket('**/ws', (ws) => {
    const server = ws.connectToServer();
    ws.onMessage((message) => {
      if (holdIceCandidates && JSON.parse(message).type === 'candidate') {
        pendingCandidates.push(() => server.send(message));
        return;
      }
      server.send(message);
    });
    server.onMessage((message) => {
      const data = JSON.parse(message);
      if (data.type === 'answer') answerReceived = true;
      if (holdIceCandidates && data.type === 'candidate') {
        pendingCandidates.push(() => ws.send(message));
        return;
      }
      if (data.type === 'frame-metadata') {
        if (holdIceCandidates) metadataBeforeIce++;
        if (dropFrameMetadata) return;
      } else if (holdIceCandidates && answerReceived && data.frame_results_packet_b64) {
        framesDuringIceSetup++;
      }
      ws.send(message);
    });
  });

  await page.addInitScript(() => {
    const RGBA_COMPONENTS = 4;
    const ALPHA_COMPONENT = 3;
    const observed = window.overlaySmoke = {
      matchedFrames: 0,
      mismatchedFrames: 0,
      framesWithOverlay: 0,
      consecutiveClearFrames: 0,
    };
    let currentTimestamp;
    let frameMetadata;
    window.addEventListener('video-frame-metadata', (event) => {
      if (currentTimestamp === undefined) return;
      frameMetadata = event.detail;
      if (frameMetadata) {
        if (frameMetadata.rtp_timestamp === currentTimestamp) observed.matchedFrames++;
        else observed.mismatchedFrames++;
      }
    });

    const requestFrame = HTMLVideoElement.prototype.requestVideoFrameCallback;
    HTMLVideoElement.prototype.requestVideoFrameCallback = function (callback) {
      return requestFrame.call(this, (now, frame) => {
        currentTimestamp = frame.rtpTimestamp;
        frameMetadata = undefined;
        callback(now, frame);
        const canvas = document.getElementById('clientOsdCanvas');
        if (canvas?.width && canvas?.height) {
          const pixels = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
          const hasOverlay = pixels.some((value, index) =>
            index % RGBA_COMPONENTS === ALPHA_COMPONENT && value !== 0);
          if (frameMetadata && hasOverlay) observed.framesWithOverlay++;
          observed.consecutiveClearFrames = frameMetadata === null && !hasOverlay
            ? observed.consecutiveClearFrames + 1 : 0;
        }
        currentTimestamp = undefined;
      });
    };
  });

  const video = page.locator('#video');
  const objects = page.locator('#inferenceOutputBody .inference-layer').filter({
    has: page.locator('.inference-layer-kind', { hasText: /^BoxDetections$/ }),
  });

  await page.goto('/', { waitUntil: 'domcontentloaded' });

  // Keep ICE incomplete while the pipeline runs: metadata must not delay signaling.
  await expect.poll(() => framesDuringIceSetup).toBeGreaterThanOrEqual(MIN_FRAMES_DURING_ICE_SETUP);
  expect(metadataBeforeIce).toBe(0);
  holdIceCandidates = false;
  for (const send of pendingCandidates) send();

  await expect.poll(() => video.evaluate((element) =>
    element.readyState >= 2 && element.videoWidth > 0 && element.currentTime > 0
  )).toBe(true);
  await expect(objects.locator('.inference-detection').first()).toBeVisible();
  await page.getByRole('button', { name: 'Show performance metrics', exact: true }).click();
  const fpsRow = page.locator('#performanceMetricsBody tr').filter({ hasText: /^Pipeline/ });
  await expect(fpsRow.locator('td').nth(1)).toHaveText(/^\d+\.\d FPS$/);
  // A fresh browser gets editable defaults without using Add overlay.
  await page.getByRole('button', { name: 'Overlays', exact: true }).click();
  await expect(page.getByRole('switch', { name: /^Show Bounding boxes/ }).first()).toBeChecked();
  await page.getByRole('button', { name: 'Overlays', exact: true }).click();
  await expect.poll(() => page.evaluate(() => window.overlaySmoke.matchedFrames))
    .toBeGreaterThanOrEqual(MIN_OBSERVED_FRAMES);
  await expect.poll(() => page.evaluate(() => window.overlaySmoke.framesWithOverlay))
    .toBeGreaterThan(0);
  expect(await page.evaluate(() => window.overlaySmoke.mismatchedFrames)).toBe(0);

  // Keep real video flowing but withhold its metadata: stale overlays must disappear.
  dropFrameMetadata = true;
  await page.evaluate(() => { window.overlaySmoke.consecutiveClearFrames = 0; });
  await expect.poll(() => page.evaluate(() => window.overlaySmoke.consecutiveClearFrames))
    .toBeGreaterThanOrEqual(MIN_OBSERVED_FRAMES);
});

});

test('a tracker input filter can be installed, replaced and disabled during playback', async ({page}) => {
  const boxProducer = 'opkinfer0/opk-std-ops-GenericPostprocess-0';
  await page.addInitScript(producer => {
    window.addEventListener('metadata-message', ({detail}) => {
      const frame = detail.frame_results;
      const boxes = frame?.layers.find(layer => layer.payloadType === 'BoxDetections'
        && layer.producer?.instanceId === producer)?.detections;
      const excluded = new Set(frame?.exclusions.filter(record => record.source === producer)
        .flatMap(record => record.ids));
      window.trackerSelection = boxes?.length ? {
        allExcluded: boxes.every(box => excluded.has(box.data.uuid)), noneExcluded: excluded.size === 0,
      } : null;
    });
  }, boxProducer);
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  const addFilter = page.getByRole('button', {name: 'Add input filter to opktracker0', exact: true});
  const dialog = page.locator('#filterPicker');
  async function setFilter(script, parameter, value) {
    await addFilter.click();
    await dialog.locator('#filterScript').selectOption(script);
    if (parameter) await dialog.getByLabel(parameter, {exact: true}).fill(value);
    await dialog.getByRole('button', {name: 'Set filter'}).click();
    await expect(dialog).toBeHidden();
    await expect(page.locator('#filterStatus')).toContainText(
      script ? `Loaded ${script} on opktracker0 (input)` : 'Disabled filter on opktracker0 (input)');
  }
  // Establish playback before changing a filter, so startup/frame-loss failures are
  // distinguished from filter behavior instead of being hidden by cleanup assertions.
  await expect.poll(() => page.locator('#video').evaluate(video =>
    video.readyState >= 2 && video.videoWidth > 0 && video.currentTime > 0
  ), {message: 'Video is flowing before filter changes'}).toBe(true);
  await expect.poll(() => page.evaluate(() => window.trackerSelection?.noneExcluded),
    {message: 'Unfiltered detections arrive before filter changes'}).toBe(true);
  let cleared = false;
  try {
    await setFilter('select_faces.py', 'limit', '0');
    await expect.poll(() => page.evaluate(() => window.trackerSelection?.allExcluded)).toBe(true);
    await setFilter('filter_by_confidence.py', 'min_confidence', '0');
    await expect.poll(() => page.evaluate(() => window.trackerSelection?.noneExcluded)).toBe(true);
    await setFilter('select_faces.py', 'limit', '0');
    await expect.poll(() => page.evaluate(() => window.trackerSelection?.allExcluded)).toBe(true);
    await setFilter('');
    cleared = true;
    await expect.poll(() => page.evaluate(() => window.trackerSelection?.noneExcluded)).toBe(true);
  } finally {
    if (!cleared) {
      if (await dialog.isVisible()) await dialog.getByRole('button', {name: 'Cancel'}).click();
      await setFilter('');
    }
  }
});

test('smoke server survives the former 30-second frame limit', async ({request}) => {
  // This wait exercises server lifetime, rather than waiting for a UI condition.
  await new Promise(resolve => setTimeout(resolve, 31000));
  const response = await request.get('/opk-config.js');
  expect(response.ok()).toBe(true);
  expect(await response.text()).toContain('window.OPK_CONFIG');
});

for (const activity of ['keyboard editing', 'image decoding']) {
  test(`new default overlays preserve existing controls during ${activity}`, async ({page}) => {
    await page.routeWebSocket('**/ws', () => {});
    await page.addInitScript(() => {
      const decode = window.createImageBitmap.bind(window);
      window.createImageBitmap = async (...args) => {
        const image = await decode(...args);
        await new Promise(resolve => { window.finishOverlayImage = resolve; });
        return image;
      };
    });
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    const emit = payloadType => page.evaluate(payloadType => {
      window.dispatchEvent(new CustomEvent('metadata-message', {detail: {frame_results: {layers: [{
        payloadType, model: payloadType, producer: {instanceId: `test/${payloadType}`, component: 'test'}, detections: [],
      }]}}}));
    }, payloadType);
    await emit('SegmentationMasks');
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    const card = page.locator('.overlay-card').filter({hasText: 'Background replacement'});
    await card.locator('.overlay-toggle').click();
    const original = await card.elementHandle();
    const opacity = card.getByLabel('Opacity', {exact: true});
    if (activity === 'keyboard editing') {
      await opacity.fill('0.42');
      await opacity.focus();
    } else {
      const image = await page.evaluate(() => {
        const canvas = document.createElement('canvas');
        canvas.width = canvas.height = 2;
        canvas.getContext('2d').fillRect(0, 0, 2, 2);
        return canvas.toDataURL('image/png').split(',')[1];
      });
      await card.getByLabel('Background image', {exact: true}).setInputFiles({
        name: 'background.png', mimeType: 'image/png', buffer: Buffer.from(image, 'base64'),
      });
      await expect(card).toContainText('Preparing image');
      await expect.poll(() => page.evaluate(() => typeof window.finishOverlayImage)).toBe('function');
    }
    await emit('BoxDetections');
    await expect(page.locator('.overlay-card')).toHaveCount(2);
    expect(await original.evaluate(element => element.isConnected)).toBe(true);
    await expect(card.locator('.overlay-toggle')).toHaveAttribute('aria-expanded', 'true');
    if (activity === 'keyboard editing') {
      await expect(opacity).toBeFocused();
      await expect(opacity).toHaveValue('0.42');
      await page.keyboard.press('ArrowRight');
      await expect(opacity).toHaveValue('0.43');
    } else {
      await page.evaluate(() => window.finishOverlayImage());
      await expect(card).toContainText('Image prepared locally');
      await expect.poll(() => page.evaluate(() => JSON.parse(localStorage.getItem('opk-overlays:v3'))
        .overlays.find(overlay => overlay.featureId === 'background-replacement').settings.image)).toMatch(/^data:image\//);
    }
    await emit('BoxDetections');
    await expect(page.locator('.overlay-card')).toHaveCount(2);
    expect(await original.evaluate(element => element.isConnected)).toBe(true);
    await page.evaluate(() => window.dispatchEvent(new CustomEvent('metadata-connection', {detail: {connected: false}})));
    await emit('SegmentationMasks');
    await emit('BoxDetections');
    await expect(page.locator('.overlay-card')).toHaveCount(2);
    expect(await original.evaluate(element => element.isConnected)).toBe(true);
  });
}

test('default overlays are editable, removable and persistent without adding an overlay', async ({page}) => {
  await page.routeWebSocket('**/ws', () => {});
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  const emit = (producer = 'detector/boxes', matched = true) => page.evaluate(({producer, matched}) => {
    const frame = {layers: [{payloadType: 'BoxDetections', model: 'Example detector',
      producer: {instanceId: producer, component: 'example/parser', implementation: 'Example'},
      detections: [{type: 'Rect', data: {uuid: 'box', x: 20, y: 30, width: 40, height: 50}}]}]};
    Object.defineProperties(document.getElementById('video'), {
      videoWidth: {configurable: true, value: 100}, videoHeight: {configurable: true, value: 100},
    });
    Object.defineProperties(document.getElementById('clientOsdCanvas'), {
      clientWidth: {configurable: true, value: 100}, clientHeight: {configurable: true, value: 100},
    });
    window.dispatchEvent(new CustomEvent(matched ? 'video-frame-results' : 'metadata-message', {
      detail: matched ? frame : {frame_results: frame},
    }));
  }, {producer, matched});
  const painted = () => page.locator('#clientOsdCanvas').evaluate(canvas =>
    canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data.some((value, i) => i % 4 === 3 && value > 0));
  await emit('detector/boxes', false);
  await page.getByRole('button', {name: 'Overlays', exact: true}).click();
  const card = page.locator('.overlay-card');
  await expect(card).toHaveCount(1);
  await expect(card).toContainText('Bounding boxes · Example detector');
  await expect.poll(painted).toBe(false); // Live discovery does not draw unmatched metadata.
  await emit();
  await expect.poll(painted).toBe(true);
  await card.locator('.overlay-toggle').click();
  await card.getByLabel('Color', {exact: true}).fill('#00ff00');
  await card.getByLabel('Color', {exact: true}).dispatchEvent('change');
  await expect.poll(() => page.locator('#clientOsdCanvas').evaluate(canvas => {
    const pixels = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
    return pixels.some((value, i) => i % 4 === 1 && value === 255 && pixels[i - 1] === 0 && pixels[i + 2] > 0);
  })).toBe(true);
  await card.getByRole('switch').focus();
  await page.keyboard.press('Space');
  await expect.poll(painted).toBe(false);
  await page.reload({waitUntil: 'domcontentloaded'});
  await emit();
  await page.getByRole('button', {name: 'Overlays', exact: true}).click();
  await expect(card).toHaveCount(1);
  await expect(card.getByRole('switch')).not.toBeChecked();
  await card.locator('.overlay-toggle').click();
  await expect(card.getByLabel('Color', {exact: true})).toHaveValue('#00ff00');
  await card.getByRole('switch').focus();
  await page.keyboard.press('Space');
  await expect.poll(painted).toBe(true);
  await card.locator('.overlay-remove').click();
  await emit();
  await expect(card).toHaveCount(0);
  await expect.poll(painted).toBe(false);
  await page.reload({waitUntil: 'domcontentloaded'});
  await emit();
  await page.getByRole('button', {name: 'Overlays', exact: true}).click();
  await expect(card).toHaveCount(0);
  await emit('another/boxes');
  await expect(card).toHaveCount(1);
  await expect(card.getByRole('switch')).toBeChecked();
});

test('media actions stay visible and distinguish capture from playback', async ({page}) => {
  await page.addInitScript(() => {
    navigator.mediaDevices.getUserMedia = () => new Promise((_resolve, reject) => { window.rejectCapture = reject; });
  });
  await page.routeWebSocket('**/ws', async ws => {
    if (new URL(ws.url()).port === String(await page.evaluate(() => window.OPK_CONFIG.ctrlPort)))
      ws.send(JSON.stringify({pipeline_state: {audio: true, microphone: true, playing: true}, models: []}));
  });
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  const mic = page.locator('#microphoneBtn');
  const audio = page.locator('#muteUnmuteBtn');
  await expect(mic).toHaveText('Unmute Mic');
  await expect(audio).toHaveText('Unmute Audio');
  await expect(page.locator('#microphoneStatus')).toBeHidden();
  await expect(page.locator('#cameraStatus')).toBeHidden();
  for (const width of [1366, 390]) {
    await page.setViewportSize({width, height: 768});
    await expect.poll(() => page.evaluate(() => {
      const sidebar = document.getElementById('sidePanel').getBoundingClientRect();
      const buttons = [...document.querySelectorAll('.controls-actions button')].map(button => button.getBoundingClientRect());
      return buttons.every(rect => rect.width > 0 && rect.left >= sidebar.left && rect.right <= sidebar.right
        && rect.top >= sidebar.top && rect.bottom <= sidebar.bottom)
        && buttons.every((a, i) => buttons.slice(i + 1).every(b =>
          a.right <= b.left || b.right <= a.left || a.bottom <= b.top || b.bottom <= a.top));
    })).toBe(true);
  }
  await audio.click();
  await expect(audio).toHaveAccessibleName('Mute Audio');
  await expect(page.locator('#muteUnmuteIcon')).toHaveAttribute('data-icon', 'volume-2');
  await mic.click();
  await expect(mic).toHaveText('Mute Mic');
  await expect(mic).toHaveAccessibleName('Mute Mic');
  await expect(page.locator('#microphoneIcon')).toHaveAttribute('data-icon', 'mic');
  await expect(page.locator('#microphoneStatus')).toContainText('permission');
  await expect(page.locator('#microphoneStatus')).toBeVisible();
  await mic.click();
  await expect(mic).toHaveText('Unmute Mic');
  await expect(page.locator('#microphoneStatus')).toBeHidden();
  await expect(audio).toHaveText('Mute Audio');
  await mic.click();
  await page.evaluate(() => window.rejectCapture(new Error('Permission denied')));
  await expect(mic).toHaveText('Unmute Mic');
  await expect(page.locator('#microphoneIcon')).toHaveAttribute('data-icon', 'mic-off');
  await expect(page.locator('#microphoneStatus')).toContainText('Permission denied');
  await expect(page.locator('#microphoneStatus')).toBeVisible();
  await audio.click();
  await expect(audio).toHaveText('Unmute Audio');
  await expect(page.locator('#muteUnmuteIcon')).toHaveAttribute('data-icon', 'volume-x');
});

test('model and overlay switches share compact geometry and accessible interaction', async ({page}) => {
  await page.emulateMedia({reducedMotion: 'reduce'});
  const sent = [];
  await page.routeWebSocket('**/ws', async ws => {
    if (new URL(ws.url()).port !== String(await page.evaluate(() => window.OPK_CONFIG.ctrlPort))) return;
    ws.onMessage(message => sent.push(JSON.parse(message)));
    ws.send(JSON.stringify({pipeline_state: {audio: false, microphone: false, playing: true}, models: [
      {name: 'Example', element_name: 'example', active: false},
    ]}));
  });
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  await page.getByRole('button', {name: 'Overlays', exact: true}).click();
  await page.locator('#addOverlayBtn').click();
  await page.locator('#overlayFeature').selectOption('background-replacement');
  await page.locator('#saveOverlayBtn').click();
  const model = page.locator('#models-container [role=switch]');
  const overlay = page.locator('.overlay-visible [role=switch]');
  const geometry = selector => page.locator(selector).evaluate(input => {
    const track = input.nextElementSibling;
    const thumb = track.firstElementChild.getBoundingClientRect();
    const bounds = track.getBoundingClientRect();
    const hit = input.getBoundingClientRect();
    return {width: bounds.width, height: bounds.height, thumbWidth: thumb.width, thumbHeight: thumb.height,
      offset: thumb.left - bounds.left, contained: thumb.left >= bounds.left && thumb.right <= bounds.right,
      hitHeight: hit.height, color: getComputedStyle(track).backgroundColor};
  });
  for (const colorScheme of ['light', 'dark']) {
    await page.emulateMedia({colorScheme, reducedMotion: 'reduce'});
    const offsets = [];
    for (const checked of [false, true]) {
      await model.setChecked(checked);
      await overlay.setChecked(checked);
      await page.mouse.move(0, 0);
      const sidebar = await geometry('#models-container [role=switch]');
      offsets.push(sidebar.offset);
      expect(sidebar).toEqual(await geometry('.overlay-visible [role=switch]'));
      expect(sidebar.contained).toBe(true);
      expect(sidebar.width).toBeGreaterThan(sidebar.height);
      expect(sidebar.hitHeight).toBeGreaterThan(sidebar.height);
    }
    expect(offsets[1]).toBeGreaterThan(offsets[0]);
  }
  expect(sent.some(message => message.type === 'model_toggle' && message.name === 'example')).toBe(true);
  await model.focus();
  await page.keyboard.press('Space');
  await expect(model).not.toBeChecked();
  await expect(page.locator('#models-container .model-toggle-track')).toHaveCSS('outline-style', 'solid');
  await model.evaluate(input => { input.disabled = true; });
  await expect(model).toBeDisabled();
  await page.keyboard.press('Space');
  await expect(model).not.toBeChecked();
});

test('background replacement retains graded masks through bounded gaps without timing drift', async ({page}) => {
  await page.routeWebSocket('**/ws', () => {});
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  const result = await page.evaluate(() => {
    let now = 0;
    performance.now = () => now;
    const video = document.getElementById('video');
    const canvas = document.getElementById('clientOsdCanvas');
    Object.defineProperties(video, {videoWidth: {value: 3}, videoHeight: {value: 1}});
    Object.defineProperties(canvas, {clientWidth: {value: 300}, clientHeight: {value: 100}});
    const frame = (pixels, empty = false) => ({layers: [{payloadType: 'SegmentationMasks', model: 'RVM fixture',
      producer: {instanceId: 'rvm/mask', component: 'test', implementation: 'RVM'},
      detections: empty ? [] : [{type: 'SegmentationMask', data: {
        width: 3, height: 1, encoding: 1, meaning: 1, pixels: Uint8Array.from(pixels),
        space: {frameId: 1n, width: 3, height: 1, originX: 0, originY: 0, extentWidth: 3, extentHeight: 1},
      }}]}]});
    const emit = detail => window.dispatchEvent(new CustomEvent('video-frame-results', {detail}));
    const sample = () => [50, 150, 250].map(x => canvas.getContext('2d').getImageData(
      Math.floor(x * devicePixelRatio), Math.floor(50 * devicePixelRatio), 1, 1).data[3]);
    const failures = [];
    const check = (step, expected) => {
      const actual = sample();
      if (actual.some((value, i) => value !== expected[i])) failures.push({step, actual, expected});
    };
    const clear = [0, 0, 0];
    // Exercise more than ten minutes of monotonic presentation time without waiting in real time.
    for (let cycle = 0; cycle < 600; cycle++) {
      const pixels = cycle % 2 ? [255, 128, 0] : [0, 128, 255];
      now += 1000;
      emit(frame(pixels));
      check(`${cycle}: fresh`, pixels);
      emit(null);
      now += 99;
      emit(null);
      check(`${cycle}: held`, pixels);
      // Live-channel masks must neither replace the held mask nor renew its deadline.
      window.dispatchEvent(new CustomEvent('metadata-message', {detail: {frame_results: frame([255, 255, 255])}}));
      check(`${cycle}: live`, pixels);
      now += 1;
      emit(null);
      check(`${cycle}: expired`, clear);
    }
    emit(frame([0, 128, 255]));
    emit(null);
    now += 50;
    emit(frame([255, 128, 0]));
    now += 60;
    check('fresh match cancels expiry', [255, 128, 0]);
    emit(frame([], true));
    check('valid empty clears immediately', clear);
    emit(frame([0, 128, 255]));
    emit(null);
    window.dispatchEvent(new CustomEvent('video-frame-metadata', {detail: {frame_results_encoding: 'invalid'}}));
    check('invalid matched packet clears immediately', clear);
    emit(frame([0, 128, 255]));
    emit(null);
    video.dispatchEvent(new Event('emptied'));
    check('stream reset clears immediately', clear);
    return {failures, elapsedMs: now};
  });
  expect(result.failures).toEqual([]);
  expect(result.elapsedMs).toBeGreaterThan(600000);
});

test('signaling diagnostics render as text', async ({ page }) => {
  const messages = ['camera ready', '<em>camera & light</em>'];
  await page.routeWebSocket('**/ws', async (ws) => {
    const signalingUrl = new URL(ws.url());
    signalingUrl.port = await page.evaluate(() => window.OPK_CONFIG.wsPort);
    if (ws.url() !== signalingUrl.href) {
      return;
    }
    for (const type of messages) ws.send(JSON.stringify({ type }));
  });

  await page.goto('/', { waitUntil: 'domcontentloaded' });

  for (const message of messages) {
    await expect(page.locator('#log')).toContainText(`Received signaling message: ${message}`);
  }
});

test('the log socket reconnects independently and Copy includes both log sources', async ({ page, context }) => {
  const timestampMs = Date.UTC(2026, 0, 2, 3, 4, 5, 678);
  const initial = {timestampMs, severity: 'Error', message: '<em>runtime failure</em>'};
  const live = {timestampMs: timestampMs + 1000, severity: 'Warn', message: 'runtime live warning'};
  const replayed = {timestampMs: timestampMs + 2000, severity: 'Notice', message: 'runtime on reconnect'};
  const latest = {timestampMs: timestampMs + 3000, severity: 'Info', message: 'runtime after overrun'};
  const signalingMessage = 'Received signaling message: signaling stays';
  const batch = (reset, records, droppedRecords) =>
    JSON.stringify({type: 'runtime_logs', reset, records, droppedRecords, replayComplete: reset});
  const controlRequests = [];
  const stateReport = state => JSON.stringify({
    pipeline_state: {state, pending: '', playing: state === 'PLAYING', audio: false, microphone: false},
    models: [],
  });
  let logSocket;
  let subscriptions = 0;
  let controlConnections = 0;
  await context.grantPermissions(['clipboard-read', 'clipboard-write']);
  await page.routeWebSocket('**/ws', async ws => {
    const port = Number(new URL(ws.url()).port);
    const config = page.evaluate(() => window.OPK_CONFIG);
    ws.onMessage(async message => {
      const {ctrlPort, runtimeLogPort} = await config;
      const request = JSON.parse(message);
      if (port === runtimeLogPort && request.type === 'subscribe_runtime_logs') {
        logSocket = ws;
        subscriptions += 1;
        ws.send(batch(true, subscriptions === 1 ? [initial] : [initial, live, replayed]));
      }
      if (port === ctrlPort) {
        controlRequests.push(request);
        if (request.type === 'change_pipeline_state') ws.send(stateReport(request.state));
      }
    });
    const {ctrlPort, wsPort} = await config;
    if (port === ctrlPort) {
      controlConnections += 1;
      ws.send(stateReport('PLAYING'));
    }
    if (port === wsPort) {
      ws.send(JSON.stringify({type: 'signaling stays'}));
    }
  });
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  await page.getByRole('button', {name: 'Show debug log'}).click();

  const log = page.locator('#log');
  const error = log.locator('.log-line').filter({hasText: initial.message});
  const warning = log.locator('.log-line').filter({hasText: live.message});
  const signaling = log.locator('.log-line').filter({hasText: signalingMessage});
  await expect(error).toHaveText('[2026-01-02T03:04:05.678Z] OPK runtime · Error <em>runtime failure</em>');
  await expect(error.locator('em')).toHaveCount(0);
  await expect(signaling).toContainText('WebRTC · Info');
  logSocket.send(batch(false, [live]));
  await expect(warning).toHaveCount(1);

  const pause = page.getByRole('button', {name: 'Pause pipeline'});
  await expect(pause).toBeEnabled();
  await logSocket.close();
  await pause.click();
  await expect.poll(() => controlRequests).toEqual([{type: 'change_pipeline_state', state: 'PAUSED'}]);
  await expect(page.getByRole('button', {name: 'Play pipeline'})).toBeEnabled();
  await expect.poll(() => subscriptions).toBe(2);
  expect(controlConnections).toBe(1);
  await expect(log).toContainText(replayed.message);
  await expect(error).toHaveCount(1);
  await expect(warning).toHaveCount(1);
  await expect(signaling).toHaveCount(1);

  logSocket.send(batch(false, [latest], 42));
  const gap = log.locator('.log-line').filter({hasText: 'Skipped 42 runtime log records'});
  const newest = log.locator('.log-line').filter({hasText: latest.message});
  await expect(log.locator('.log-line').filter({hasText: /Skipped 42 runtime log records|runtime after overrun/}))
    .toHaveText([/OPK runtime · Warning Skipped 42 runtime log records/, /runtime after overrun/]);
  await expect(error).toBeVisible();
  await expect(warning).toBeVisible();
  await expect(log.getByText(replayed.message, {exact: false})).toBeVisible();
  await expect(signaling).toBeVisible();

  await page.getByRole('button', {name: 'Copy debug log'}).click();
  await expect(page.getByRole('button', {name: 'Copied', exact: true})).toBeVisible();
  const copied = await page.evaluate(() => navigator.clipboard.readText());
  expect(copied).toContain(await error.textContent());
  expect(copied).toContain(await warning.textContent());
  expect(copied).toContain(await signaling.textContent());
  expect(copied).toContain(await gap.textContent());

  const fillCount = 1023;
  for (let offset = 0; offset < fillCount; offset += 64) {
    logSocket.send(batch(false, Array.from({length: Math.min(64, fillCount - offset)}, (_, index) => ({
      timestampMs, severity: 'Debug', message: `bounded row ${offset + index}`,
    }))));
  }
  await expect(log.getByText(`bounded row ${fillCount - 1}`, {exact: false})).toHaveCount(1);
  await expect(log.locator('.log-tag').filter({hasText: 'OPK runtime'})).toHaveCount(1024);
  await expect(gap).toHaveCount(0);
  await expect(newest).toHaveCount(1);
  await expect(error).toHaveCount(0);
  await expect(warning).toHaveCount(0);
  await expect(signaling).toHaveCount(1);

  for (const invalidCount of [0, -1, 0.5, '1', Number.MAX_SAFE_INTEGER + 1]) {
    logSocket.send(batch(false, [], invalidCount));
  }
  logSocket.send(batch(false, [], 1));
  await expect(log.locator('.log-line').filter({hasText: /Skipped .* runtime log record/}))
    .toHaveText([/Skipped 1 runtime log record$/]);
});

test('Debug log preserves the reading position during chunked replay and live updates', async ({page}) => {
  const timestampMs = Date.UTC(2026, 0, 2);
  const record = (message, severity = 'Error', sequence) => ({
    timestampMs, severity, message, sequence: sequence === undefined ? undefined : String(sequence),
  });
  const batch = (records, reset = false, droppedRecords, replayComplete = false) =>
    JSON.stringify({type: 'runtime_logs', reset, records, droppedRecords, replayComplete});
  const history = Array.from({length: 1020}, (_, index) => record(`Replay row ${index}`, 'Error', index));
  const sendReplay = (records, reset = true) => {
    for (let index = 0; index < records.length; index += 64) {
      logSocket.send(batch(records.slice(index, index + 64), reset && index === 0, undefined,
        index + 64 >= records.length));
    }
  };
  let logSocket;
  let signaling;
  let subscriptions = 0;
  await page.emulateMedia({reducedMotion: 'reduce'});
  await page.routeWebSocket('**/ws', async ws => {
    const port = Number(new URL(ws.url()).port);
    const config = page.evaluate(() => window.OPK_CONFIG);
    ws.onMessage(async message => {
      if (port !== (await config).runtimeLogPort || JSON.parse(message).type !== 'subscribe_runtime_logs') return;
      logSocket = ws;
      if (++subscriptions === 1) ws.send(batch(history.slice(0, 64), true));
    });
    if (port === (await config).wsPort) signaling = ws;
  });
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  await page.getByRole('button', {name: 'Show debug log'}).click();

  const log = page.locator('#log');
  const findRow = message => log.locator('.log-line').filter({hasText: message});
  const info = page.getByRole('group', {name: 'Severity'}).getByRole('button', {name: 'Info'});
  const position = () => log.evaluate(el => el.scrollTop);
  const distance = () => log.evaluate(el => el.scrollHeight - el.clientHeight - el.scrollTop);
  const setDistance = pixels => log.evaluate((el, gap) => {
    el.scrollTop = el.scrollHeight - el.clientHeight - gap;
  }, pixels);
  const setPosition = pixels => log.evaluate((el, top) => { el.scrollTop = top; }, pixels);
  const waitForRow = async message => {
    await expect(findRow(message)).toHaveCount(1);
    await page.evaluate(() => new Promise(requestAnimationFrame));
  };
  await waitForRow(/Replay row 63$/);
  await expect(findRow('Replay row 1019')).toHaveCount(0);
  sendReplay(history.slice(64), false);
  await waitForRow('Replay row 1019');
  await expect.poll(() => !!signaling).toBe(true);

  await info.click();
  await setDistance(12);
  const nearTail = await position();
  logSocket.send(batch([record('Hidden runtime traffic', 'Info')]));
  await waitForRow('Hidden runtime traffic');
  await expect(findRow('Hidden runtime traffic')).toBeHidden();
  expect(await position()).toBe(nearTail);
  signaling.send(JSON.stringify({type: 'Hidden signaling traffic'}));
  await waitForRow('Received signaling message: Hidden signaling traffic');
  expect(await position()).toBe(nearTail);

  await info.click();
  await setPosition(200);
  logSocket.send(batch([record('Visible runtime while reading')]));
  await waitForRow('Visible runtime while reading');
  expect(await position()).toBe(200);
  signaling.send(JSON.stringify({type: 'Visible signaling while reading'}));
  await waitForRow('Received signaling message: Visible signaling while reading');
  expect(await position()).toBe(200);

  await setDistance(24);
  logSocket.send(batch([record('Visible runtime follows the tail')]));
  await waitForRow('Visible runtime follows the tail');
  expect(await distance()).toBeLessThan(1);
  await setDistance(12);
  signaling.send(JSON.stringify({type: 'Visible signaling follows the tail'}));
  await waitForRow('Received signaling message: Visible signaling follows the tail');
  expect(await distance()).toBeLessThan(1);
  await setDistance(12);
  logSocket.send(batch([], false, 23));
  await waitForRow('Skipped 23 runtime log records');
  expect(await distance()).toBeLessThan(1);

  await setPosition(300);
  logSocket.send(batch([record('Eviction starts'), record('Eviction finishes')]));
  await waitForRow('Eviction finishes');
  await expect(findRow(/Replay row 0$/)).toHaveCount(0);
  expect(await distance()).toBeGreaterThan(24);

  const rowOffset = row => row.evaluate(el => {
    const log = el.parentElement;
    return el.getBoundingClientRect().top - log.getBoundingClientRect().top - log.clientTop;
  });
  const reconnect = async () => {
    const next = subscriptions + 1;
    await logSocket.close();
    await expect.poll(() => subscriptions).toBe(next);
  };
  const anchor = findRow(/Replay row 683$/);
  const signalingRow = await findRow('Received signaling message: Visible signaling while reading').elementHandle();
  await setPosition(await position() + await rowOffset(anchor) + 7);
  const anchorOffset = await rowOffset(anchor);
  expect(Math.abs(anchorOffset + 7)).toBeLessThan(1);

  await reconnect();
  logSocket.send(batch(history.slice(100, 164), true));
  await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
  expect(Math.abs(await rowOffset(anchor) - anchorOffset)).toBeLessThan(1);
  await expect(findRow('Eviction finishes')).toHaveCount(1);
  await setPosition(await position() + 4);
  const updatedOffset = await rowOffset(anchor);
  const restored = record('Replacement complete', 'Error', 1020);
  sendReplay([...history.slice(164), restored], false);
  await waitForRow(restored.message);
  await expect(findRow(/Replay row 99$/)).toHaveCount(0);
  expect(Math.abs(await rowOffset(anchor) - updatedOffset)).toBeLessThan(1);
  expect(await signalingRow.evaluate(el => el.isConnected)).toBe(true);

  await reconnect();
  logSocket.send(batch([record('Interrupted replay row')], true));
  await reconnect();
  await expect(findRow('Interrupted replay row')).toHaveCount(0);
  expect(Math.abs(await rowOffset(anchor) - updatedOffset)).toBeLessThan(1);

  const tail = record('Replacement while following the tail', 'Error', 1021);
  await setDistance(12);
  sendReplay([...history.slice(100), tail]);
  await waitForRow(tail.message);
  expect(await distance()).toBeLessThan(1);

  await setPosition(await position() + await rowOffset(anchor) + 7);
  const oldPosition = await position();
  await reconnect();
  const shortHistory = history.slice(-32);
  // A process restart can reuse the sequence. A different timestamp makes it a different row.
  shortHistory[0] = {...history[683], timestampMs: timestampMs + 1, message: 'Reused sequence'};
  sendReplay(shortHistory);
  await waitForRow('Reused sequence');
  await expect(anchor).toHaveCount(0);
  expect((await position()) + await distance()).toBeLessThan(oldPosition);
  expect(await distance()).toBeLessThan(1);

  logSocket.send(batch([record('Visible after the clamp', 'Error', 1022)]));
  await waitForRow('Visible after the clamp');
  expect(await distance()).toBeGreaterThan(0);
  await log.hover();
  await page.mouse.wheel(0, 600);
  await expect.poll(distance).toBeLessThan(1);
  logSocket.send(batch([record('Follows after deliberate scrolling', 'Error', 1023)]));
  await waitForRow('Follows after deliberate scrolling');
  expect(await distance()).toBeLessThan(1);
});

test('Debug log exclusions and inference stage apply to visible rows, replay and Copy', async ({page, context}) => {
  const timestampMs = Date.UTC(2026, 0, 2, 3, 4, 5, 678);
  const records = [
    {severity: 'Warn', stageId: 'camera-a', message: 'Camera A warning'},
    {severity: 'Error', stageId: 'camera-a', message: 'Camera A error'},
    {severity: 'Info', stageId: 'camera-a', message: 'Camera A info'},
    {severity: 'Error', stageId: 'camera-b', message: 'Camera B error'},
    {severity: 'Notice', stageId: 'removed-stage', message: 'Retired stage notice'},
    {severity: 'Error', message: 'Unattributed OPK error'},
    {severity: 'Debug', message: 'OPK debug detail'},
  ].map(record => ({...record, timestampMs}));
  const requests = {control: [], logs: []};
  let logSocket;
  let sentSignalingFixture = false;
  await context.grantPermissions(['clipboard-read', 'clipboard-write']);
  await page.routeWebSocket('**/ws', async ws => {
    const port = Number(new URL(ws.url()).port);
    const config = page.evaluate(() => window.OPK_CONFIG);
    ws.onMessage(async message => {
      const {ctrlPort, runtimeLogPort} = await config;
      if (port === ctrlPort) requests.control.push(JSON.parse(message));
      if (port !== runtimeLogPort) return;
      const request = JSON.parse(message);
      requests.logs.push(request);
      if (request.type !== 'subscribe_runtime_logs') return;
      logSocket = ws;
      const replay = requests.logs.length === 1 ? records : [
        ...records, {timestampMs, severity: 'Warn', stageId: 'camera-a', message: 'Replayed warning'},
        {timestampMs, severity: 'Error', message: 'Replayed error'},
      ];
      ws.send(JSON.stringify({type: 'runtime_logs', reset: true, replayComplete: true, records: replay}));
    });
    const {ctrlPort, wsPort} = await config;
    if (port === ctrlPort) {
      ws.send(JSON.stringify({
        pipeline_state: {audio: false, microphone: false, playing: true, state: 'PLAYING'},
        models: [
          {element_name: 'model-1', displayName: 'Detector', stageId: 'camera-a'},
          {element_name: 'model-2', displayName: 'Detector', stageId: 'camera-b'},
          {element_name: 'model-3', displayName: 'Classifier', stageId: 'quiet-stage'},
        ],
      }));
    }
    if (port === wsPort && !sentSignalingFixture) {
      sentSignalingFixture = true;
      ws.send(JSON.stringify({type: 'WebRTC fixture'}));
      ws.send('{');
    }
  });
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  await page.getByRole('button', {name: 'Show debug log'}).click();

  const findRow = message => page.locator('#log .log-line').filter({hasText: message});
  const warning = findRow('Camera A warning');
  const error = findRow('Camera A error');
  const info = findRow('Camera A info');
  const otherStage = findRow('Camera B error');
  const retired = findRow('Retired stage notice');
  const unattributed = findRow('Unattributed OPK error');
  const debug = findRow('OPK debug detail');
  const signaling = findRow('Received signaling message: WebRTC fixture');
  const webrtcError = findRow(/WebRTC · Error Invalid signaling message:/);
  const severities = page.getByRole('group', {name: 'Severity'});
  const sources = page.getByRole('group', {name: 'Source'});
  const infoButton = severities.getByRole('button', {name: 'Info'});
  const warnButton = severities.getByRole('button', {name: 'Warning'});
  const errorButton = severities.getByRole('button', {name: 'Error'});
  const noticeButton = severities.getByRole('button', {name: 'Notice'});
  const debugButton = severities.getByRole('button', {name: 'Debug'});
  const rtcButton = sources.getByRole('button', {name: 'WebRTC'});
  const runtimeButton = sources.getByRole('button', {name: 'OPK runtime'});
  const stages = page.getByRole('combobox', {name: 'Inference stages', exact: true});
  for (const button of [infoButton, warnButton, errorButton, noticeButton, debugButton, rtcButton, runtimeButton]) {
    await expect(button).toHaveAttribute('aria-pressed', 'true');
  }
  await expect(stages).toHaveValue('');
  await expect(stages.locator('option[value="camera-a"]')).toHaveText('Detector (camera-a)');
  await expect(stages.locator('option[value="camera-b"]')).toHaveText('Detector (camera-b)');
  await expect(stages.locator('option[value="removed-stage"]')).toHaveText('removed-stage');
  await expect(stages.locator('option[value="quiet-stage"]')).toHaveText('Classifier');
  await expect(warning).toContainText('OPK runtime · Warning · Detector (camera-a)');
  await expect(webrtcError).toBeVisible();

  await expect(info).toBeVisible();
  await expect(signaling).toBeVisible();
  await infoButton.press('Space');
  await expect(infoButton).toHaveAttribute('aria-pressed', 'false');
  await expect(infoButton).toHaveCSS('text-decoration-line', 'none');
  await expect(info).toBeHidden();
  await expect(signaling).toBeHidden();
  await expect(warning).toBeVisible();
  await expect(webrtcError).toBeVisible();

  await warnButton.focus();
  await page.keyboard.press('Space');
  await expect(warnButton).toHaveAttribute('aria-pressed', 'false');
  await expect(warnButton).toHaveCSS('text-decoration-line', 'none');
  await expect(warning).toBeHidden();
  await expect(info).toBeHidden();
  await expect(error).toBeVisible();
  await warnButton.click();
  await expect(warning).toBeVisible();
  await expect(info).toBeHidden();
  await infoButton.click();
  await expect(info).toBeVisible();
  await expect(signaling).toBeVisible();

  await errorButton.click();
  for (const row of [error, otherStage, unattributed, webrtcError]) await expect(row).toBeHidden();
  for (const row of [warning, info, debug, retired, signaling]) await expect(row).toBeVisible();
  await errorButton.press('Enter');
  await expect(webrtcError).toBeVisible();

  await noticeButton.press('Space');
  await expect(noticeButton).toHaveAttribute('aria-pressed', 'false');
  await expect(retired).toBeHidden();
  await expect(debug).toBeVisible();
  await noticeButton.click();
  await expect(retired).toBeVisible();

  await debugButton.click();
  await expect(debugButton).toHaveAttribute('aria-pressed', 'false');
  await expect(debug).toBeHidden();
  await expect(retired).toBeVisible();
  await debugButton.press('Enter');
  await expect(debug).toBeVisible();

  await rtcButton.click();
  await expect(runtimeButton).toBeDisabled();
  await runtimeButton.press('Space');
  await expect(runtimeButton).toHaveAttribute('aria-pressed', 'true');
  await expect(signaling).toBeHidden();
  await expect(debug).toBeVisible();
  await rtcButton.click();
  await runtimeButton.click();
  await expect(signaling).toBeVisible();
  await expect(info).toBeHidden();
  await runtimeButton.click();

  await stages.selectOption('removed-stage');
  await expect(retired).toBeVisible();
  await expect(info).toBeHidden();
  await stages.selectOption('camera-a');
  await warnButton.click();
  await errorButton.click();
  await noticeButton.click();
  await debugButton.click();
  await expect(info).toBeVisible();
  for (const row of [warning, error, otherStage, unattributed, retired, signaling]) {
    await expect(row).toBeHidden();
  }
  await runtimeButton.click();
  await expect(rtcButton).toBeDisabled();
  await expect(stages).toBeDisabled();
  await expect(signaling).toBeVisible();
  await expect(info).toBeHidden();
  await runtimeButton.click();
  await expect(rtcButton).toBeEnabled();
  await expect(stages).toHaveValue('camera-a');
  await page.getByRole('button', {name: 'Copy debug log'}).click();
  await expect(page.getByRole('button', {name: 'Copied', exact: true})).toBeVisible();
  const copied = await page.evaluate(() => navigator.clipboard.readText());
  expect(copied).toBe((await info.textContent()).trim());

  await expect(infoButton).toBeDisabled();
  await infoButton.click({force: true});
  await infoButton.press('Space');
  await expect(infoButton).toHaveAttribute('aria-pressed', 'true');
  await expect(info).toBeVisible();
  await errorButton.click();
  await expect(infoButton).toBeEnabled();
  await infoButton.click();
  await expect(errorButton).toBeDisabled();
  await stages.selectOption('quiet-stage');
  await expect(page.locator('#copyDebugLogBtn')).toBeDisabled();
  await stages.selectOption('');

  const checkErrorOnlyCopy = async () => {
    await expect(stages).toHaveValue('');
    for (const button of [infoButton, warnButton, noticeButton, debugButton]) {
      await expect(button).toHaveAttribute('aria-pressed', 'false');
    }
    for (const button of [errorButton, rtcButton, runtimeButton]) {
      await expect(button).toHaveAttribute('aria-pressed', 'true');
    }
    for (const row of [error, unattributed, otherStage, webrtcError]) await expect(row).toBeVisible();
    for (const row of [info, warning, retired, debug, signaling]) {
      await expect(row).toHaveCount(1);
      await expect(row).toBeHidden();
    }
    const visibleRows = page.locator('#log .log-line:visible');
    const errorRows = page.locator('#log .log-line[data-severity="Error"]');
    const expected = (await errorRows.allTextContents()).map(text => text.trim());
    await expect(visibleRows).toHaveText(expected);
    await page.locator('#copyDebugLogBtn').click();
    await expect.poll(() => page.evaluate(() => navigator.clipboard.readText())).toBe(expected.join('\n'));
  };
  await checkErrorOnlyCopy();

  await logSocket.close();
  await expect.poll(() => requests.logs).toEqual([
    {type: 'subscribe_runtime_logs'}, {type: 'subscribe_runtime_logs'},
  ]);
  await expect(findRow('Replayed warning')).toHaveCount(1);
  await expect(findRow('Replayed warning')).toBeHidden();
  await expect(findRow('Replayed error')).toBeVisible();
  await checkErrorOnlyCopy();
  await infoButton.click();
  await expect(info).toBeVisible();
  await expect(signaling).toBeVisible();
  expect(requests.control).toEqual([]);
});

test('Debug log filters use the theme button styles and wrap in a narrow panel', async ({page}) => {
  await page.setViewportSize({width: 1200, height: 800});
  await page.emulateMedia({reducedMotion: 'reduce'});
  await page.routeWebSocket('**/ws', ws => {
    const port = Number(new URL(ws.url()).port);
    const runtimePort = page.evaluate(() => window.OPK_CONFIG.runtimeLogPort);
    ws.onMessage(async message => {
      if (port !== await runtimePort || JSON.parse(message).type !== 'subscribe_runtime_logs') return;
      const timestampMs = Date.now();
      ws.send(JSON.stringify({
        type: 'runtime_logs', reset: true, records: [
          {timestampMs, severity: 'Warn', message: 'Theme warning fixture'},
          {timestampMs, severity: 'Error', message: 'Theme error fixture'},
          {timestampMs, severity: 'Notice', message: 'Theme notice fixture'},
          {timestampMs, severity: 'Debug', message: 'Theme debug fixture'},
        ],
      }));
    });
  });
  await page.goto('/', {waitUntil: 'domcontentloaded'});
  await page.getByRole('button', {name: 'Show debug log'}).click();

  const panel = page.locator('[data-debug-log-section]');
  const filters = panel.locator('.debug-log-filters');
  const info = filters.getByRole('button', {name: 'Info'});
  const warning = filters.getByRole('button', {name: 'Warning'});
  const error = filters.getByRole('button', {name: 'Error'});
  const notice = filters.getByRole('button', {name: 'Notice'});
  const debug = filters.getByRole('button', {name: 'Debug'});
  const warningRow = panel.locator('.log-line').filter({hasText: 'Theme warning fixture'});
  const errorRow = panel.locator('.log-line').filter({hasText: 'Theme error fixture'});
  const noticeRow = panel.locator('.log-line').filter({hasText: 'Theme notice fixture'});
  const debugRow = panel.locator('.log-line').filter({hasText: 'Theme debug fixture'});

  const secondaryColors = [];
  for (const colorScheme of ['light', 'dark']) {
    await page.emulateMedia({colorScheme, reducedMotion: 'reduce'});
    await page.mouse.move(0, 0);
    const colors = await page.evaluate(() => {
      const probe = document.body.appendChild(document.createElement('span'));
      const resolve = token => {
        probe.style.color = `var(--wfr-${token})`;
        return getComputedStyle(probe).color;
      };
      const result = {
        included: resolve('bg-interactive-primary-default'),
        includedHover: resolve('bg-interactive-primary-hover'),
        includedText: resolve('txt-interactive-accent-default'),
        includedHoverText: resolve('txt-interactive-accent-hover'),
        excluded: resolve('bg-interactive-secondary-default'),
        excludedHover: resolve('bg-interactive-secondary-hover'),
        excludedText: resolve('txt-interactive-default'),
        excludedHoverText: resolve('txt-interactive-hover'),
        focus: resolve('bdr-focus'),
        warning: resolve('txt-system-warning'),
        error: resolve('txt-system-danger'),
      };
      probe.remove();
      return result;
    });
    secondaryColors.push(colors.excluded);
    await expect(warningRow.locator('.log-severity')).toHaveCSS('color', colors.warning);
    await expect(errorRow.locator('.log-severity')).toHaveCSS('color', colors.error);
    for (const [previous, button, row] of [
      [info, warning, warningRow], [error, notice, noticeRow], [notice, debug, debugRow],
    ]) {
      await page.mouse.move(0, 0);
      await expect(button).toHaveAttribute('aria-pressed', 'true');
      await expect(button).toHaveCSS('background-color', colors.included);
      await expect(button).toHaveCSS('color', colors.includedText);
      await button.hover();
      await expect(button).toHaveCSS('background-color', colors.includedHover);
      await expect(button).toHaveCSS('color', colors.includedHoverText);

      await page.mouse.move(0, 0);
      await previous.focus();
      await page.keyboard.press('Tab');
      await expect(button).toBeFocused();
      await expect(button).toHaveCSS('outline-style', 'solid');
      await expect(button).toHaveCSS('outline-color', colors.focus);
      await page.keyboard.press('Space');
      await expect(button).toHaveAttribute('aria-pressed', 'false');
      await expect(button).toHaveCSS('background-color', colors.excluded);
      await expect(button).toHaveCSS('color', colors.excludedText);
      await expect(button).toHaveCSS('outline-color', colors.focus);
      await expect(button).toHaveCSS('text-decoration-line', 'none');
      await expect(row).toBeHidden();
      await expect(errorRow).toBeVisible();

      await button.hover();
      await expect(button).toHaveCSS('background-color', colors.excludedHover);
      await expect(button).toHaveCSS('color', colors.excludedHoverText);
      await button.click();
      await expect(row).toBeVisible();
    }
  }
  expect(new Set(secondaryColors).size).toBe(2);

  const divider = page.locator('[data-bottom-column-resize="inference-debug"]');
  const {x, y, width, height} = await divider.boundingBox();
  await page.mouse.move(x + width / 2, y + height / 2);
  await page.mouse.down();
  await page.mouse.move(1199, y + height / 2, {steps: 10});
  await page.mouse.up();
  const groups = filters.getByRole('group');
  const measureGroups = () => groups.evaluateAll(elements => elements.map(group => {
    const buttons = [...group.querySelectorAll('button')].map(button => button.getBoundingClientRect());
    return {
      width: group.getBoundingClientRect().width,
      rows: new Set(buttons.map(button => button.top)).size,
    };
  }));
  const requiredWidth = Math.max(...(await measureGroups()).map(group => group.width));
  await expect.poll(() => filters.evaluate(el => el.getBoundingClientRect().width))
    .toBeGreaterThanOrEqual(requiredWidth);
  await expect.poll(() => filters.evaluate(el => el.getBoundingClientRect().width))
    .toBeLessThan(requiredWidth + 2);
  expect((await measureGroups()).map(group => group.rows)).toEqual([1, 1]);
  expect(await filters.evaluate(toolbar => {
    const bounds = toolbar.getBoundingClientRect();
    const controls = [...toolbar.querySelectorAll('button, select')].map(el => el.getBoundingClientRect());
    return {
      wrapped: new Set(controls.map(rect => rect.top)).size > 1,
      fits: controls.every(rect => rect.left >= bounds.left - 1 && rect.right <= bounds.right + 1),
    };
  })).toEqual({wrapped: true, fits: true});
  const stage = filters.getByRole('combobox', {name: 'Inference stages', exact: true});
  await stage.scrollIntoViewIfNeeded();
  await expect(stage).toBeInViewport({ratio: 1});
  const log = panel.locator('#log');
  await log.scrollIntoViewIfNeeded();
  await expect(log).toBeInViewport({ratio: 1});
  await notice.click();
  await debug.click();
  await expect(noticeRow).toBeHidden();
  await expect(debugRow).toBeHidden();
  await expect(errorRow).toBeVisible();

  await page.setViewportSize({width: 320, height: 800});
  const severity = filters.getByRole('group', {name: 'Severity'});
  const sizes = await severity.evaluate(group => ({
    group: group.getBoundingClientRect().width,
    available: group.parentElement.clientWidth,
    rows: new Set([...group.querySelectorAll('button')].map(button => button.offsetTop)).size,
  }));
  expect(sizes.group).toBeLessThanOrEqual(sizes.available + 1);
  expect(sizes.rows).toBeGreaterThan(1);
});

test('Wafer controls work in both themes with keyboard and persisted overlays', async ({ page }, testInfo) => {
  await page.routeWebSocket('**/ws', () => {});
  await page.emulateMedia({ colorScheme: 'dark' });
  await page.goto('/', { waitUntil: 'domcontentloaded' });
  await page.evaluate(() => document.fonts.ready);
  await expect(page.locator('body')).toHaveCSS('font-family', /Lato/);
  expect(await page.evaluate(() => [...document.fonts].some(font =>
    font.family === 'Lato' && font.status === 'loaded'))).toBe(true);
  await expect(page.locator('#clientOsdControlsBtn [data-icon]')).toHaveCSS('mask-image', /layers\.svg/);
  await page.getByRole('button', { name: 'Overlays', exact: true }).click();
  await page.locator('#addOverlayBtn').click();
  await page.locator('#overlayFeature').selectOption('background-replacement');
  await page.locator('#saveOverlayBtn').click();
  const toggle = page.getByRole('switch', { name: /^Show Background replacement/ });
  await expect(page.locator('#addOverlayBtn')).toBeFocused();
  await toggle.focus();
  await page.keyboard.press('Space');
  await expect(toggle).not.toBeChecked();
  await expect(page.locator('.overlay-visible .model-toggle-track')).toHaveCSS('outline-style', 'solid');
  await page.locator('.overlay-toggle').click();
  const card = page.locator('.overlay-card');
  await card.getByLabel('Background image', { exact: true }).setInputFiles({
    name: 'invalid.png', mimeType: 'image/png', buffer: Buffer.from('not an image'),
  });
  await expect(card.locator('input[type=file]')).toHaveAttribute('aria-invalid', 'true');
  await expect(card.locator('[data-state=danger]')).toContainText('Could not prepare');
  await card.getByRole('button', { name: 'Clear image', exact: true }).click();
  await expect(card.locator('input[type=file]')).toHaveAttribute('aria-invalid', 'false');

  const surface = () => page.locator('.sidebar').evaluate(el => getComputedStyle(el).backgroundColor);
  const darkSurface = await surface();
  for (const theme of ['dark', 'light']) {
    await page.emulateMedia({ colorScheme: theme });
    if (theme === 'light') await expect.poll(surface).not.toBe(darkSurface);
    expect(await page.evaluate(() => document.documentElement.scrollWidth > innerWidth)).toBe(false);
    await testInfo.attach(`wafer-${theme}`, { body: await page.screenshot(), contentType: 'image/png' });
  }
  await page.reload({ waitUntil: 'domcontentloaded' });
  await page.getByRole('button', { name: 'Overlays', exact: true }).click();
  await expect(toggle).not.toBeChecked();
  await page.locator('#addOverlayBtn').click();
  await expect(page.locator('#overlayFeature')).toBeFocused();
  await page.keyboard.press('Escape');
  await expect(page.locator('#overlayDialog')).not.toBeVisible();
  await expect(page.locator('#addOverlayBtn')).toBeFocused();
  await page.setViewportSize({ width: 390, height: 844 });
  expect(await page.evaluate(() => document.documentElement.scrollWidth > innerWidth)).toBe(false);
  await page.locator('.overlay-remove').click();
  await expect(page.locator('.overlay-card')).toHaveCount(0);
});

test('cancelled source choices do not bind a waiting overlay', async ({ page }) => {
  await page.routeWebSocket('**/ws', () => {});
  await page.goto('/', { waitUntil: 'domcontentloaded' });
  await page.getByRole('button', { name: 'Overlays', exact: true }).click();
  await page.locator('#addOverlayBtn').click();
  await page.locator('#overlayFeature').selectOption('gaze');
  await page.locator('#saveOverlayBtn').click();
  await page.evaluate(() => window.dispatchEvent(new CustomEvent('metadata-message', {
    detail: { frame_results: { layers: ['gaze A', 'gaze B'].map(model => ({
      payloadType: 'GazeMeasurements', contentType: 'eyeYawPitch', model, detections: [],
    })) } },
  })));
  await page.locator('#addOverlayBtn').click();
  await page.locator('#overlayFeature').selectOption('gaze');
  await page.locator('#overlayOutput').selectOption({ label: 'gaze B' });
  await page.locator('#cancelOverlayBtn').click();
  await page.locator('.overlay-toggle').click();
  await page.getByRole('button', { name: 'Change source…', exact: true }).click();
  await expect(page.locator('#overlayOutput')).toHaveValue('');
  await expect(page.locator('#saveOverlayBtn')).toBeDisabled();
  await page.locator('#overlayOutput').selectOption({ label: 'gaze A' });
  await page.locator('#saveOverlayBtn').click();
  expect(await page.evaluate(() => JSON.parse(localStorage.getItem('opk-overlays:v3'))
    .overlays[0].selection.primary.model)).toBe('gaze A');
});

test('continuous controls preview without rewriting saved background images', async ({ page }) => {
  await page.routeWebSocket('**/ws', () => {});
  await page.addInitScript(() => {
    window.overlayWrites = 0;
    const setItem = Storage.prototype.setItem;
    Storage.prototype.setItem = function (key, value) {
      if (key === 'opk-overlays:v3') window.overlayWrites++;
      return setItem.call(this, key, value);
    };
    const strokeRect = CanvasRenderingContext2D.prototype.strokeRect;
    CanvasRenderingContext2D.prototype.strokeRect = function (...args) {
      if (this.canvas.id === 'clientOsdCanvas') window.drawnOpacity = this.globalAlpha;
      return strokeRect.apply(this, args);
    };
  });
  await page.goto('/', { waitUntil: 'domcontentloaded' });
  await page.getByRole('button', { name: 'Overlays', exact: true }).click();
  await page.locator('#addOverlayBtn').click();
  await page.locator('#overlayFeature').selectOption('background-replacement');
  await page.locator('#saveOverlayBtn').click();
  await page.locator('.overlay-toggle').click();
  const png = await page.evaluate(() => {
    const canvas = document.createElement('canvas');
    canvas.width = canvas.height = 1024;
    const ctx = canvas.getContext('2d');
    const image = ctx.createImageData(1024, 1024);
    const bytes = new Uint8Array(image.data.buffer);
    for (let i = 0; i < bytes.length; i += 65536) crypto.getRandomValues(bytes.subarray(i, i + 65536));
    for (let i = 3; i < bytes.length; i += 4) bytes[i] = 255;
    ctx.putImageData(image, 0, 0);
    return canvas.toDataURL('image/png').split(',')[1];
  });
  await page.locator('.overlay-card').getByLabel('Background image', { exact: true })
    .setInputFiles({ name: 'noise.png', mimeType: 'image/png', buffer: Buffer.from(png, 'base64') });
  await expect.poll(() => page.evaluate(() => JSON.parse(localStorage.getItem('opk-overlays:v3'))
    .overlays[0].settings.image.length)).toBeGreaterThan(250000);
  await page.evaluate(() => {
    window.savedImage = JSON.parse(localStorage.getItem('opk-overlays:v3')).overlays[0].settings.image;
    const frame = { layers: [{
      payloadType: 'BoxDetections', contentType: 'genericObject', model: 'fixture',
      detections: [{ type: 'Rect', data: { x: 10, y: 10, width: 50, height: 50 } }],
    }] };
    window.dispatchEvent(new CustomEvent('video-frame-results', { detail: frame }));
  });
  await page.locator('#addOverlayBtn').click();
  await page.locator('#overlayFeature').selectOption('bounding-boxes');
  await page.locator('#saveOverlayBtn').click();
  const card = page.locator('.overlay-card').last();
  await card.locator('.overlay-toggle').click();
  const opacity = card.getByLabel('Opacity', { exact: true });
  await page.evaluate(() => { window.overlayWrites = 0; });
  await opacity.evaluate(input => {
    for (let i = 1; i <= 60; i++) {
      input.value = String(i / 100);
      input.dispatchEvent(new Event('input', { bubbles: true }));
    }
  });
  expect(await page.evaluate(() => window.overlayWrites)).toBe(0);
  await expect.poll(() => page.evaluate(() => window.drawnOpacity)).toBe(0.6);
  expect(await page.evaluate(() => JSON.parse(localStorage.getItem('opk-overlays:v3'))
    .overlays[1].settings.opacity)).toBe(1);
  await opacity.dispatchEvent('change');
  expect(await page.evaluate(() => window.overlayWrites)).toBe(1);
  expect(await page.evaluate(() => JSON.parse(localStorage.getItem('opk-overlays:v3'))
    .overlays[1].settings.opacity)).toBe(0.6);
  const color = card.getByLabel('Color', { exact: true });
  await page.evaluate(() => { window.overlayWrites = 0; });
  await color.evaluate(input => {
    for (let i = 0; i < 60; i++) {
      input.value = '#' + i.toString(16).padStart(6, '0');
      input.dispatchEvent(new Event('input', { bubbles: true }));
    }
  });
  expect(await page.evaluate(() => window.overlayWrites)).toBe(0);
  await expect(card.locator('.overlay-swatch')).toHaveCSS('background-color', 'rgb(0, 0, 59)');
  await color.dispatchEvent('change');
  expect(await page.evaluate(() => window.overlayWrites)).toBe(1);
  expect(await page.evaluate(() => JSON.parse(localStorage.getItem('opk-overlays:v3'))
    .overlays[0].settings.image === window.savedImage)).toBe(true);
});

test('hiding an empty output dock gives the full height to the video', async ({ page }) => {
  await page.routeWebSocket('**/ws', () => {});
  await page.emulateMedia({ reducedMotion: 'reduce' });
  await page.goto('/', { waitUntil: 'domcontentloaded' });
  await page.locator('#toggleInferenceOutput').click();
  await expect(page.locator('body')).toHaveClass(/output-panels-empty/);
  await page.locator('#outputsVisibilityBtn').click();
  await expect(page.locator('body')).toHaveClass(/outputs-hidden/);
  await expect.poll(() => page.locator('.main-content').evaluate(el =>
    el.style.getPropertyValue('--bottom-dock-current-height'))).toBe('');
  const heights = await page.evaluate(() => ({
    video: document.querySelector('.video-wrapper').getBoundingClientRect().height,
    main: document.querySelector('.main-content').getBoundingClientRect().height,
  }));
  expect(heights.video).toBeCloseTo(heights.main, 1);
  await page.locator('#outputsVisibilityBtn').click();
  await expect(page.locator('.bottom-dock')).toBeVisible();
  await expect.poll(() => page.locator('.bottom-dock').evaluate(el => el.getBoundingClientRect().height)).toBe(48);
});

test.describe('semantic class maps', () => {
  test.use({ deviceScaleFactor: 2 });

  test('SDK Uint32 labels and void values paint only the declared image region', async ({page}) => {
    await page.routeWebSocket('**/ws', () => {});
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    await page.evaluate(() => {
      const pixels = new Uint8Array(8);
      new DataView(pixels.buffer).setUint32(4, 0xf2345678, true);
      const frame = {layers: [{payloadType: 'SemanticSegmentationMasks', model: 'wide-crop', contentType: 'custom', detections: [
        {type: 'SemanticSegmentationMask', data: {width: 2, height: 1, encoding: 2, pixels, labelSet: 'test:wide', voidValue: 0,
          space: {frameId: 42n, width: 6, height: 4, originX: 1, originY: 1, extentWidth: 3, extentHeight: 2}}},
      ]}]};
      Object.defineProperties(document.getElementById('video'), {videoWidth: {configurable: true, value: 6}, videoHeight: {configurable: true, value: 4}});
      Object.defineProperties(document.getElementById('clientOsdCanvas'), {clientWidth: {configurable: true, value: 600}, clientHeight: {configurable: true, value: 600}});
      window.dispatchEvent(new CustomEvent('metadata-message', {detail: {frame_results: frame}}));
      window.dispatchEvent(new CustomEvent('video-frame-results', {detail: frame}));
    });
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    await page.locator('#addOverlayBtn').click();
    await page.locator('#overlayFeature').selectOption('semantic-segmentation');
    await page.locator('#saveOverlayBtn').click();
    const card = page.locator('.overlay-card');
    await card.locator('.overlay-toggle').click();
    await card.getByLabel('Opacity', {exact: true}).fill('1');
    await card.getByLabel('Opacity', {exact: true}).dispatchEvent('change');
    const color = card.getByLabel('Class 4063516280 (4063516280) color', {exact: true});
    await color.fill('#00ff00');
    await color.dispatchEvent('change');
    await expect(card.locator('.overlay-class-row')).toHaveCount(1);
    await expect.poll(() => page.locator('#clientOsdCanvas').evaluate(canvas =>
      [[300, 500], [600, 500], [1000, 500], [600, 40]].map(([x, y]) => [...canvas.getContext('2d').getImageData(x, y, 1, 1).data])))
      .toEqual([[0, 0, 0, 0], [0, 255, 0, 255], [0, 0, 0, 0], [0, 0, 0, 0]]);
  });

  test('palette pixels, legend and saved opacity follow only the matched source', async ({ page }) => {
    await page.routeWebSocket('**/ws', () => {});
    await page.goto('/', { waitUntil: 'domcontentloaded' });
    const emit = (type = 'video-frame-results', model = 'semantic', pixels = [0, 13, 18]) => page.evaluate(({ type, model, pixels }) => {
      const frame = { layers: [
        { payloadType: 'FrameContext', detections: [{ type: 'VideoFrame', data: {
          uuid: '42', originalWidth: 3, originalHeight: 1,
        } }] },
        { payloadType: 'SemanticSegmentationMasks', contentType: 'semanticSegmentation',
          labelFamily: 'example-classes', model, detections: [{ type: 'SemanticSegmentationMask', data: {
            parentUuid: 'unrelated', width: 3, height: 1, encoding: 1, pixels: Uint8Array.from(pixels), labelSet: 'test:classes',
            space: {frameId: 42n, width: 3, height: 1, originX: 0, originY: 0, extentWidth: 3, extentHeight: 1},
          } }] },
      ] };
      // Square display, wide source, and DPR 2 make incorrect containment/scaling visible.
      Object.defineProperties(document.getElementById('video'), {
        videoWidth: { configurable: true, value: 3 }, videoHeight: { configurable: true, value: 1 },
      });
      Object.defineProperties(document.getElementById('clientOsdCanvas'), {
        clientWidth: { configurable: true, value: 600 }, clientHeight: { configurable: true, value: 600 },
      });
      window.dispatchEvent(new CustomEvent(type, { detail: type === 'metadata-message' ? { frame_results: frame } : frame }));
    }, { type, model, pixels });
    const sample = () => page.locator('#clientOsdCanvas').evaluate(canvas => {
      const ctx = canvas.getContext('2d');
      return [[200, 600], [600, 600], [1000, 600], [600, 100]].map(([x, y]) =>
        [...ctx.getImageData(x, y, 1, 1).data]);
    });
    const clear = [[0, 0, 0, 0], [0, 0, 0, 0], [0, 0, 0, 0], [0, 0, 0, 0]];
    await emit('metadata-message');
    await page.getByRole('button', { name: 'Overlays', exact: true }).click();
    await page.locator('#addOverlayBtn').click();
    await page.locator('#overlayFeature').selectOption('semantic-segmentation');
    await page.locator('#saveOverlayBtn').click();
    const card = page.locator('.overlay-card');
    await card.locator('.overlay-toggle').click();
    const legend = card.getByRole('region', { name: 'Class legend' });
    await expect(legend).toContainText('Waiting for matching video metadata');
    await expect.poll(sample).toEqual(clear);
    const opacity = card.getByLabel('Opacity', { exact: true });
    await opacity.fill('1');
    await opacity.dispatchEvent('change');
    await emit();
    const colors = [[64, 64, 64, 255], [184, 88, 64, 255], [112, 112, 64, 255], [0, 0, 0, 0]];
    await expect.poll(sample).toEqual(colors);
    await expect(legend.locator('.overlay-class-row')).toHaveCount(3);
    await expect(legend.locator('.overlay-class-name').first()).toHaveAttribute('placeholder', 'Class 0');
    await expect(legend.locator('.overlay-class-name[aria-description="Present in masks"]')).toHaveCount(3);
    // Nearest-neighbor sampling leaves the class boundary sharp, not interpolated.
    expect(await page.locator('#clientOsdCanvas').evaluate(canvas =>
      [...canvas.getContext('2d').getImageData(399, 600, 2, 1).data]))
      .toEqual([64, 64, 64, 255, 184, 88, 64, 255]);
    await emit('metadata-message', 'semantic', [1, 1, 1]);
    await expect.poll(sample).toEqual(colors);
    await expect(card.getByRole('textbox', {name: 'Class 0 name', exact: true})).toBeVisible();
    await opacity.fill('0.25');
    await opacity.dispatchEvent('change');
    await expect.poll(async () => (await sample()).map(pixel => pixel[3])).toEqual([64, 64, 64, 0]);
    const classColor = card.getByLabel('Class 0 (0) color', {exact: true});
    await classColor.evaluate(input => {
      input.value = '#00ff00';
      input.dispatchEvent(new Event('input', {bubbles: true}));
      input.dispatchEvent(new Event('change', {bubbles: true}));
    });
    const classOpacity = card.getByLabel('Class 0 (0) opacity', {exact: true});
    await classOpacity.fill('0.5');
    await classOpacity.dispatchEvent('change');
    await expect.poll(async () => (await sample())[0]).toEqual([0, 255, 0, 32]);
    const classVisible = card.getByRole('switch', {name: 'Class 13 (13) visible', exact: true});
    await classVisible.focus();
    await page.keyboard.press('Space');
    await expect.poll(async () => (await sample())[1][3]).toBe(0);
    // Incoming frames preserve the actual control node/focus during adjustments.
    await classOpacity.focus();
    await emit();
    await expect(classOpacity).toBeFocused();
    await expect.poll(async () => (await sample())[0][3]).toBe(32);
    const className = card.getByRole('textbox', {name: 'Class 0 name', exact: true});
    await className.fill('person');
    await emit();
    await expect(className).toBeFocused();
    await expect(className).toHaveValue('person');
    await className.press('Enter');
    await emit('video-frame-results', 'other-source');
    await expect.poll(sample).toEqual(clear);
    await expect(legend).toContainText('Waiting for source');
    await emit('video-frame-results', 'semantic', [0]);
    await expect.poll(sample).toEqual(clear);
    await expect(legend).toContainText('Invalid or oversized');
    await emit();
    const overlayVisible = card.getByRole('switch', {name: /^Show Semantic segmentation/});
    await overlayVisible.focus();
    await page.keyboard.press('Space');
    await expect.poll(sample).toEqual(clear);
    await expect(legend).toContainText('Overlay hidden');
    await expect(legend.locator('.overlay-class-name[aria-description="Present in masks"]')).toHaveCount(3);
    await emit('video-frame-results', 'semantic', [18, 18, 18]);
    await expect.poll(sample).toEqual(clear);
    await expect(legend.locator('.overlay-class-name[aria-description="Present in masks"]')).toHaveCount(1);
    expect(await className.evaluate(input => input.parentElement.title)).toContain('Absent from masks');
    await page.reload({ waitUntil: 'domcontentloaded' });
    await page.getByRole('button', { name: 'Overlays', exact: true }).click();
    await card.locator('.overlay-toggle').click();
    await expect(opacity).toHaveValue('0.25');
    await expect(classColor).toHaveValue('#00ff00');
    await expect(classOpacity).toHaveValue('0.5');
    await expect(classVisible).not.toBeChecked();
    await expect(className).toHaveValue('person');
    await expect(overlayVisible).not.toBeChecked();
    await overlayVisible.focus();
    await page.keyboard.press('Space');
    await emit();
    await expect.poll(async () => (await sample())[0][3]).toBe(32);
    await page.evaluate(() => window.dispatchEvent(new CustomEvent('video-frame-results', { detail: null })));
    await expect.poll(sample).toEqual(clear);
    await expect(legend).toContainText('Waiting for matching video metadata');
    expect(await className.evaluate(input => input.parentElement.title)).toContain('Unavailable');
    await className.fill('');
    await className.press('Tab');
    expect(await page.evaluate(() => JSON.parse(localStorage.getItem('opk-overlays:v3'))
      .overlays[0].settings.classes[0].label)).toBeUndefined();
    await expect(className).toHaveAttribute('placeholder', 'Class 0');
    await className.fill('person');
    await className.press('Enter');
    const otherName = card.getByRole('textbox', {name: 'Class 13 name', exact: true});
    await otherName.fill('vehicle');
    await otherName.press('Enter');
    await card.getByRole('button', {name: 'Reset labels', exact: true}).click();
    await expect(className).toHaveValue('');
    await expect(otherName).toHaveValue('');
    expect(await page.evaluate(() => JSON.parse(localStorage.getItem('opk-overlays:v3'))
      .overlays[0].settings.classes)).toEqual({
        0: {enabled: true, color: '#00ff00', opacity: 0.5},
        13: {enabled: false, color: '#b85840', opacity: 1},
      });
    await card.locator('.overlay-remove').click();
    await emit();
    await expect.poll(sample).toEqual(clear);
  });
});

test.describe('instance masks', () => {
  test.use({ deviceScaleFactor: 2 });

  test('fine crop masks retain visible cells across paused-frame resize and DPR changes', async ({page}) => {
    await page.routeWebSocket('**/ws', () => {});
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    await page.evaluate(() => {
      const pixels = new Uint8Array(16);
      pixels[0] = 1;
      const frame = {layers: [{payloadType: 'InstanceSegmentationMasks', model: 'fine-crop', detections: [{
        type: 'InstanceSegmentationMask', data: {width: 4, height: 4, encoding: 1, pixels,
          labelSet: 'test:classes', classId: 0, confidence: null, box: null,
          space: {frameId: 42n, width: 4, height: 4, originX: 1, originY: 1, extentWidth: 1, extentHeight: 1}},
      }]}]};
      Object.defineProperties(document.getElementById('video'), {videoWidth: {configurable: true, value: 4}, videoHeight: {configurable: true, value: 4}});
      Object.defineProperties(document.getElementById('clientOsdCanvas'), {clientWidth: {configurable: true, value: 400}, clientHeight: {configurable: true, value: 400}});
      window.dispatchEvent(new CustomEvent('metadata-message', {detail: {frame_results: frame}}));
      window.dispatchEvent(new CustomEvent('video-frame-results', {detail: frame}));
    });
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    await page.locator('#addOverlayBtn').click();
    await page.locator('#overlayFeature').selectOption('instance-segmentation');
    await page.locator('#saveOverlayBtn').click();
    for (const [size, dpr] of [[400, 2], [800, 2], [400, 1], [400, 2]]) {
      await page.evaluate(({size, dpr}) => {
        Object.defineProperty(window, 'devicePixelRatio', {configurable: true, value: dpr});
        Object.defineProperties(document.getElementById('clientOsdCanvas'), {
          clientWidth: {configurable: true, value: size}, clientHeight: {configurable: true, value: size},
        });
      }, {size, dpr});
      // The first grid cell covers one quarter of a source pixel, enlarged by the display.
      await expect.poll(() => page.locator('#clientOsdCanvas').evaluate((canvas, {size, dpr}) => {
        const context = canvas.getContext('2d');
        return [.28, .4].map(fraction => {
          const point = Math.round(size * dpr * fraction);
          return context.getImageData(point, point, 1, 1).data[3];
        });
      }, {size, dpr})).toEqual([128, 0]);
    }
  });

  test('different instance grids and crop regions replace overlap alpha without boxes', async ({page}) => {
    await page.routeWebSocket('**/ws', () => {});
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    await page.evaluate(() => {
      const space = {frameId: 42n, width: 6, height: 4, originX: 0, originY: 0, extentWidth: 6, extentHeight: 4};
      const frame = {layers: [{payloadType: 'InstanceSegmentationMasks', model: 'crop-instances', contentType: 'custom', detections: [
        {type: 'InstanceSegmentationMask', data: {width: 3, height: 3, encoding: 1, pixels: new Uint8Array(9).fill(1), space, classId: 0, labelSet: 'test:classes', confidence: null, box: null}},
        {type: 'InstanceSegmentationMask', data: {width: 1, height: 1, encoding: 1, pixels: new Uint8Array([1]),
          space: {...space, originX: 2, originY: 1, extentWidth: 2, extentHeight: 2}, classId: 1, labelSet: 'test:classes', confidence: null, box: null}},
      ]}]};
      Object.defineProperties(document.getElementById('video'), {videoWidth: {configurable: true, value: 6}, videoHeight: {configurable: true, value: 4}});
      Object.defineProperties(document.getElementById('clientOsdCanvas'), {clientWidth: {configurable: true, value: 600}, clientHeight: {configurable: true, value: 600}});
      window.dispatchEvent(new CustomEvent('metadata-message', {detail: {frame_results: frame}}));
      window.dispatchEvent(new CustomEvent('video-frame-results', {detail: frame}));
    });
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    await page.locator('#addOverlayBtn').click();
    await page.locator('#overlayFeature').selectOption('instance-segmentation');
    await page.locator('#saveOverlayBtn').click();
    const card = page.locator('.overlay-card');
    await card.locator('.overlay-toggle').click();
    await card.getByLabel('Opacity', {exact: true}).fill('1');
    await card.getByLabel('Opacity', {exact: true}).dispatchEvent('change');
    for (const id of [0, 1]) {
      const opacity = card.getByLabel(`Class ${id} (${id}) opacity`, {exact: true});
      await opacity.fill('0.5');
      await opacity.dispatchEvent('change');
    }
    await expect.poll(() => page.locator('#clientOsdCanvas').evaluate(canvas =>
      [[600, 600], [100, 300], [600, 40]].map(([x, y]) => canvas.getContext('2d').getImageData(x, y, 1, 1).data[3])))
      .toEqual([128, 128, 0]);
  });

  for (const order of [['instance-segmentation', 'semantic-segmentation'], ['semantic-segmentation', 'instance-segmentation']]) {
    test(`instance annotations remain above opaque masks: ${order.join(', ')}`, async ({ page }) => {
      await page.routeWebSocket('**/ws', () => {});
      await page.goto('/', {waitUntil: 'domcontentloaded'});
      await page.getByRole('button', {name: 'Overlays', exact: true}).click();
      for (const feature of order) {
        await page.locator('#addOverlayBtn').click();
        await page.locator('#overlayFeature').selectOption(feature);
        await page.locator('#saveOverlayBtn').click();
        const card = page.locator('.overlay-card').last();
        await card.locator('.overlay-toggle').click();
        await card.getByLabel('Opacity', {exact: true}).fill('1');
        await card.getByLabel('Opacity', {exact: true}).dispatchEvent('change');
      }
      await page.evaluate(() => {
        const pixels = new Uint8Array(35);
        for (let y = 1; y < 4; y++) pixels.fill(1, y * 7 + 1, y * 7 + 5);
        const space = {frameId: 42n, width: 7, height: 5, originX: 0, originY: 0, extentWidth: 7, extentHeight: 5};
        const bitmap = {parentUuid: 'unrelated', width: 7, height: 5, encoding: 1, labelSet: 'test:classes', space};
        Object.defineProperties(document.getElementById('video'), {
          videoWidth: {configurable: true, value: 7}, videoHeight: {configurable: true, value: 5},
        });
        Object.defineProperties(document.getElementById('clientOsdCanvas'), {
          clientWidth: {configurable: true, value: 700}, clientHeight: {configurable: true, value: 700},
        });
        window.dispatchEvent(new CustomEvent('video-frame-results', {detail: {layers: [
          {payloadType: 'FrameContext', detections: [{type: 'VideoFrame', data: {uuid: '42', originalWidth: 7, originalHeight: 5}}]},
          {payloadType: 'InstanceSegmentationMasks', contentType: 'instanceSegmentation', detections: [
            {type: 'InstanceSegmentationMask', data: {...bitmap, pixels, classId: 0, confidence: 1, box: {x: 1, y: 1, width: 4, height: 3, space, units: 0}}},
          ]},
          {payloadType: 'SemanticSegmentationMasks', contentType: 'semanticSegmentation', detections: [
            {type: 'SemanticSegmentationMask', data: {...bitmap, pixels: new Uint8Array(35)}},
          ]},
        ]}}));
      });
      await expect.poll(() => page.locator('#clientOsdCanvas').evaluate(canvas =>
        [...canvas.getContext('2d').getImageData(200, 700, 1, 1).data])).toEqual([255, 255, 255, 255]);
    });
  }

  test('separate binary objects share class controls without losing frame matching', async ({ page }) => {
    await page.routeWebSocket('**/ws', () => {});
    await page.addInitScript(() => {
      window.instanceLabels = new Set();
      const fillText = CanvasRenderingContext2D.prototype.fillText;
      CanvasRenderingContext2D.prototype.fillText = function (text, ...args) {
        if (this.canvas.id === 'clientOsdCanvas') window.instanceLabels.add(text);
        return fillText.call(this, text, ...args);
      };
    });
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    const emit = (options = {}) => page.evaluate(({model = 'instance', classId = 0, byte = 1, empty = false, live = false}) => {
      const mask = (x, width, id) => {
        const pixels = new Uint8Array(35);
        for (let y = 1; y < 4; y++) pixels.fill(byte, y * 7 + x, y * 7 + x + width);
        const space = {frameId: 42n, width: 7, height: 5, originX: 0, originY: 0, extentWidth: 7, extentHeight: 5};
        return {type: 'InstanceSegmentationMask', data: {width: 7, height: 5, encoding: 1, labelSet: 'test:classes', space,
          pixels, parentUuid: 'unrelated', classId: id, confidence: 0.75, box: {x, y: 1, width, height: 3, space, units: 0}}};
      };
      const frame = {layers: [
        {payloadType: 'FrameContext', detections: [{type: 'VideoFrame', data: {uuid: '42', originalWidth: 7, originalHeight: 5}}]},
        {payloadType: 'InstanceSegmentationMasks', contentType: 'instanceSegmentation', model,
          detections: empty ? [] : [mask(1, 4, 0), mask(3, 3, classId)]},
      ]};
      Object.defineProperties(document.getElementById('video'), {
        videoWidth: {configurable: true, value: 7}, videoHeight: {configurable: true, value: 5},
      });
      Object.defineProperties(document.getElementById('clientOsdCanvas'), {
        clientWidth: {configurable: true, value: 700}, clientHeight: {configurable: true, value: 700},
      });
      window.dispatchEvent(new CustomEvent(live ? 'metadata-message' : 'video-frame-results', {
        detail: live ? {frame_results: frame} : frame,
      }));
    }, options);
    const sample = () => page.locator('#clientOsdCanvas').evaluate(canvas =>
      [[500, 700], [700, 700], [900, 700], [100, 100]].map(([x, y]) => [...canvas.getContext('2d').getImageData(x, y, 1, 1).data]));
    const clear = Array.from({length: 4}, () => [0, 0, 0, 0]);
    await emit({live: true});
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    await page.locator('#addOverlayBtn').click();
    await page.locator('#overlayFeature').selectOption('instance-segmentation');
    await page.locator('#saveOverlayBtn').click();
    const card = page.locator('.overlay-card');
    await card.locator('.overlay-toggle').click();
    const boxes = card.getByLabel('Boxes and labels', {exact: true});
    await expect(boxes).toBeChecked();
    await boxes.uncheck();
    await card.getByLabel('Opacity', {exact: true}).fill('1');
    await card.getByLabel('Opacity', {exact: true}).dispatchEvent('change');
    await expect.poll(sample).toEqual(clear);
    await emit();
    const colors = [[64, 64, 64, 255], [255, 255, 255, 255], [64, 64, 64, 255], [0, 0, 0, 0]];
    await expect.poll(sample).toEqual(colors);
    await expect(card.locator('.overlay-class-row')).toHaveCount(1);
    await emit({empty: true, live: true});
    await expect.poll(sample).toEqual(colors);
    await boxes.check();
    await expect.poll(() => page.evaluate(() => [...window.instanceLabels])).toContain('#2 · Class 0 · 75%');
    const name = card.getByRole('textbox', {name: 'Class 0 name', exact: true});
    await name.fill('person');
    await emit();
    await expect(name).toBeFocused();
    await name.press('Enter');
    await expect.poll(() => page.evaluate(() => [...window.instanceLabels])).toContain('#1 · person · 75%');
    await boxes.uncheck();
    await card.getByLabel('Class 0 (0) opacity', {exact: true}).fill('0.5');
    await card.getByLabel('Class 0 (0) opacity', {exact: true}).dispatchEvent('change');
    await card.getByLabel('Opacity', {exact: true}).fill('0.5');
    await card.getByLabel('Opacity', {exact: true}).dispatchEvent('change');
    await expect.poll(async () => (await sample()).map(pixel => pixel[3])).toEqual([64, 64, 64, 0]);
    await emit({classId: 500});
    const visible = card.getByRole('switch', {name: 'Class 0 (0) visible', exact: true});
    await visible.focus();
    await page.keyboard.press('Space');
    await expect.poll(async () => (await sample())[0][3]).toBe(0);
    await expect.poll(async () => (await sample())[2][3]).toBe(128);
    const overlayVisible = card.getByRole('switch', {name: /^Show Instance segmentation/});
    await overlayVisible.focus();
    await page.keyboard.press('Space');
    await expect.poll(sample).toEqual(clear);
    await expect(card.locator('.overlay-class-name[aria-description="In frame"]')).toHaveCount(2);
    await overlayVisible.focus();
    await page.keyboard.press('Space');
    await expect.poll(async () => (await sample())[2][3]).toBe(128);
    await emit({classId: 500, model: 'other'});
    await expect.poll(sample).toEqual(clear);
    await emit({byte: 255});
    await expect(card).toContainText('Instance masks require binary Uint8 pixels (0 or 1).');
    await expect.poll(sample).toEqual(clear);
    await emit({empty: true});
    await expect.poll(sample).toEqual(clear);
    await page.reload({waitUntil: 'domcontentloaded'});
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    await card.locator('.overlay-toggle').click();
    await expect(name).toHaveValue('person');
    await expect(boxes).not.toBeChecked();
    await expect(visible).not.toBeChecked();
    await emit({classId: 500});
    await expect.poll(async () => (await sample())[2][3]).toBe(128);
    await page.evaluate(() => window.dispatchEvent(new CustomEvent('video-frame-results', {detail: null})));
    await expect.poll(sample).toEqual(clear);
    await expect(card).toContainText('Waiting for matching video metadata');
    await card.locator('.overlay-remove').click();
    await emit();
    await expect.poll(sample).toEqual(clear);
  });
});

test.describe('OCR overlays', () => {
  test.use({deviceScaleFactor: 2});

  test('explicit sources, subject-linked Unicode text, geometry and saved OCR controls', async ({page}) => {
    await page.routeWebSocket('**/ws', () => {});
    await page.addInitScript(() => {
      window.ocrText = [];
      const fillText = CanvasRenderingContext2D.prototype.fillText;
      const clearRect = CanvasRenderingContext2D.prototype.clearRect;
      CanvasRenderingContext2D.prototype.clearRect = function (...args) {
        if (this.canvas.id === 'clientOsdCanvas') window.ocrText = [];
        return clearRect.apply(this, args);
      };
      CanvasRenderingContext2D.prototype.fillText = function (text, x, y, ...args) {
        if (this.canvas.id === 'clientOsdCanvas') window.ocrText.push({text, x, y, font: this.font});
        return fillText.call(this, text, x, y, ...args);
      };
    });
    await page.goto('/', {waitUntil: 'domcontentloaded'});
    const emit = (options = {}) => page.evaluate(({live = false, detectorOnly = false, missing = false,
      duplicate = false, partial = false, text = 'PLATE 1234', score = 0.9, model = 'reader'} = {}) => {
      const detector = {payloadType: 'BoxDetections', model: 'detector', contentType: '', detections: [{type: 'Rect', data: {
        uuid: '200', parentUuid: '42', x: 80, y: 0, width: 160, height: 40, confidence: 0.8,
        spatialValid: true, frameWidth: 640, frameHeight: 480,
      }}]};
      const reader = {payloadType: 'Classifications', model, contentType: '', detections: [{type: 'Classification', data: {
        uuid: '300', parentUuid: 'unrelated', subjectUuid: '200', kind: 2, labelSet: '', candidates: [{text, confidence: score}],
        observedImage: {frameId: '42', frameWidth: 640, frameHeight: 480,
          x: partial ? 160 : 120, y: 0, width: partial ? 40 : 80, height: 20, spatialValid: true},
      }}]};
      const frame = {layers: [
        {payloadType: 'FrameContext', detections: [{type: 'VideoFrame', data: {uuid: '42', originalWidth: 640, originalHeight: 480}}]},
        ...(!missing ? [detector] : []), ...(duplicate ? [detector] : []), ...(!detectorOnly ? [reader] : []),
      ]};
      Object.defineProperties(document.getElementById('video'), {
        videoWidth: {configurable: true, value: 640}, videoHeight: {configurable: true, value: 480},
      });
      Object.defineProperties(document.getElementById('clientOsdCanvas'), {
        clientWidth: {configurable: true, value: 800}, clientHeight: {configurable: true, value: 800},
      });
      window.dispatchEvent(new CustomEvent(live ? 'metadata-message' : 'video-frame-results', {
        detail: live ? {frame_results: frame} : frame,
      }));
    }, options);
    const texts = () => page.evaluate(() => window.ocrText.map(item => item.text));
    const samples = () => page.locator('#clientOsdCanvas').evaluate(canvas => {
      const context = canvas.getContext('2d');
      // Assessed crop border/interior/label, letterbox, and the unused detector border.
      return [[300, 230], [400, 225], [302, 258], [200, 50], [200, 230]].map(([x, y]) => [...context.getImageData(x, y, 1, 1).data]);
    });
    const clear = Array.from({length: 5}, () => [0, 0, 0, 0]);
    await emit({live: true, detectorOnly: true});
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    await page.locator('#addOverlayBtn').click();
    await page.locator('#overlayFeature').selectOption('ocr');
    await expect(page.locator('#overlayOutput')).toBeVisible();
    await expect(page.locator('#overlayOutput')).toHaveValue('');
    await expect(page.locator('#saveOverlayBtn')).toBeDisabled();
    await emit({live: true});
    await page.locator('#overlayOutput').selectOption({label: 'reader'});
    await page.locator('#saveOverlayBtn').click();
    const card = page.locator('.overlay-card');
    await card.locator('.overlay-toggle').click();
    await expect.poll(texts).toEqual([]);
    await expect.poll(samples).toEqual(clear);
    await emit();
    await expect.poll(texts).toEqual(['PLATE 1234']);
    await expect.poll(samples).toEqual([[0, 255, 255, 255], [0, 0, 0, 0], [0, 0, 0, 199], [0, 0, 0, 0], [0, 0, 0, 0]]);
    await emit({partial: true});
    await expect.poll(texts).toEqual(['PLATE 1234']);
    await expect.poll(samples).toEqual([[0, 0, 0, 0], [0, 255, 255, 255], [0, 0, 0, 0], [0, 0, 0, 0], [0, 0, 0, 0]]);
    await emit();
    await emit({live: true, text: 'newer, unmatched'});
    await expect.poll(texts).toEqual(['PLATE 1234']);
    await card.getByLabel('Regions', {exact: true}).uncheck();
    await expect.poll(async () => (await samples())[0][3]).toBe(0);
    await expect.poll(texts).toEqual(['PLATE 1234']);
    await card.getByLabel('Recognized text', {exact: true}).uncheck();
    await expect.poll(texts).toEqual([]);
    await card.getByLabel('Text confidence', {exact: true}).check();
    await expect.poll(texts).toEqual(['Text: 90.0%']);
    await card.getByLabel('Region confidence', {exact: true}).check();
    await expect.poll(texts).toEqual(['Region: 80.0% · Text: 90.0%']);
    await emit({text: '', score: 0});
    await expect.poll(texts).toEqual(['Region: 80.0% · Text: 0.0%']);
    await card.getByLabel('Region confidence', {exact: true}).uncheck();
    await expect.poll(texts).toEqual(['Text: 0.0%']);
    await card.getByLabel('Text confidence', {exact: true}).uncheck();
    await card.getByLabel('Recognized text', {exact: true}).check();
    await card.getByLabel('Regions', {exact: true}).check();
    await card.getByLabel('Text size', {exact: true}).selectOption('24');
    await emit({text: '東京 <img src=x onerror="window.injected=true"> ' + '文'.repeat(1000)});
    await expect.poll(() => page.evaluate(() => window.ocrText[0]?.font)).toBe('24px monospace');
    await expect.poll(() => page.evaluate(() => window.ocrText[0]?.text.endsWith('…'))).toBe(true);
    expect(await page.evaluate(() => window.injected)).toBeUndefined();
    await expect(page.locator('img[src="x"]')).toHaveCount(0);
    expect(await page.evaluate(() => window.ocrText.every(item => item.x >= 0 && item.x < 800 && item.y >= 100 && item.y < 700))).toBe(true);
    await emit({missing: true});
    await expect(card).toContainText('Waiting for declared subjects and observed image coverage');
    await expect.poll(texts).toEqual([]);
    await expect.poll(samples).toEqual(clear);
    await emit({duplicate: true});
    await expect(card).toContainText('Ambiguous');
    await expect.poll(texts).toEqual([]);
    await emit({model: 'other reader'});
    await expect(card).toContainText('Waiting for source');
    await expect.poll(samples).toEqual(clear);
    await card.getByLabel('Region confidence', {exact: true}).check();
    await page.reload({waitUntil: 'domcontentloaded'});
    await page.getByRole('button', {name: 'Overlays', exact: true}).click();
    await card.locator('.overlay-toggle').click();
    await expect(card.getByLabel('Text size', {exact: true})).toHaveValue('24');
    await expect(card.getByLabel('Region confidence', {exact: true})).toBeChecked();
    await expect(card.getByLabel('Text confidence', {exact: true})).not.toBeChecked();
    await emit();
    await expect.poll(texts).toEqual(['PLATE 1234 · Region: 80.0%']);
    await page.evaluate(() => window.dispatchEvent(new CustomEvent('video-frame-results', {detail: null})));
    await expect.poll(texts).toEqual([]);
    await expect.poll(samples).toEqual(clear);
    await card.getByRole('button', {name: 'Change source…', exact: true}).click();
    await page.locator('#overlayOutput').selectOption({label: 'detector'});
    await page.locator('#saveOverlayBtn').click();
    await emit();
    await expect.poll(texts).toEqual([]);
    await card.getByLabel('Region confidence', {exact: true}).check();
    await card.getByLabel('Text confidence', {exact: true}).check();
    await expect.poll(texts).toEqual(['Region: 80.0%']);
    await card.locator('.overlay-remove').click();
    await expect.poll(samples).toEqual(clear);
  });
});
