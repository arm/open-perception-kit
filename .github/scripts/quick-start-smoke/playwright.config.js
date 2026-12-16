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

const { defineConfig } = require('@playwright/test');

const { execFileSync } = require('node:child_process');
const { resolve } = require('node:path');
const root = resolve(__dirname, '../../..');
const native = process.env.OPK_SMOKE_NATIVE === '1';
const container = native ? null : execFileSync('bash', ['-c',
  'eval "$(scripts/quick-start/detect-environment.sh --shell)" && printf %s "$OPK_CONTAINER_NAME"'],
  {cwd: root, encoding: 'utf8'}).trim();
const port = native ? '9999' : execFileSync('docker', ['exec', container, 'printenv', 'OPK_PUBLISHED_PORT_9999'],
  {encoding: 'utf8'}).trim();
const baseURL = `http://127.0.0.1:${port}`;

module.exports = defineConfig({
  testDir: __dirname,
  testMatch: 'smoke.spec.js',
  workers: 1,
  retries: 0,
  timeout: 60000,
  expect: { timeout: 30000 },
  outputDir: '../../../test-results/quick-start-smoke',
  use: {
    browserName: 'chromium',
    baseURL,
    screenshot: 'only-on-failure',
    trace: 'retain-on-failure',
  },
  webServer: {
    command: 'python3 server.py',
    cwd: __dirname,
    gracefulShutdown: {signal: 'SIGTERM', timeout: 10000},
    env: native ? {} : {OPK_CONTAINER_NAME: container},
    url: `${baseURL}/opk-config.js`,
    timeout: 60000,
    reuseExistingServer: false,
    stdout: 'pipe',
    stderr: 'pipe',
  },
});
