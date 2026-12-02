import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { chromium } from 'playwright';

const app = resolve(process.argv[2]);
const directory = await mkdtemp(join(tmpdir(), 'bare-crud-browser-'));
const environment = { ...process.env, BARE_DB: join(directory, 'app.db'),
  BARE_LISTEN: '127.0.0.1:0', BARE_INSECURE_LOOPBACK: '1', BARE_LOG_REQUESTS: '0' };
const run = (...args) => {
  const result = spawnSync(app, args, { env: environment, cwd: directory, encoding: 'utf8', timeout: 10000 });
  assert.equal(result.status, 0, result.stderr);
  return result.stdout.trim();
};

let server;
let browser;
try {
  run('migrate', 'apply');
  run('bootstrap', 'demo', 'Demo', 'https://fixture.invalid', 'owner', 'owner@example.test');
  run('bootstrap', 'other', 'Other', 'https://fixture.invalid', 'other', 'other@example.test');
  const invitation = run('invite', 'demo', 'invitee@example.test', 'member');
  const owner = run('token', 'demo', '1');
  server = spawn(app, ['serve'], { env: environment, cwd: directory, stdio: ['ignore', 'pipe', 'inherit'] });
  const lines = createInterface({ input: server.stdout });
  const base = await new Promise((resolve, reject) => {
    const timeout = setTimeout(() => reject(new Error('server did not start')), 8000);
    lines.on('line', line => {
      if (!line.startsWith('listening ')) return;
      clearTimeout(timeout);
      resolve(line.slice('listening '.length));
    });
    server.once('exit', code => { clearTimeout(timeout); reject(new Error(`server exited ${code}`)); });
  });
  const collection = `${base}/workspaces/demo/issue_label`;
  const api = `${base}/api/workspaces/demo/issue_label`;
  const seeded = await fetch(api, {
    method: 'POST', headers: { Origin: base, Authorization: `Bearer ${owner}`, 'Content-Type': 'application/json' },
    body: JSON.stringify({ resource_id: 'owner-record', title: '<em>owner</em>', rank: -1, active: true }),
  });
  assert.equal(seeded.status, 200, await seeded.text());

  browser = await chromium.launch();
  const context = await browser.newContext({ extraHTTPHeaders: { 'X-Test-Identity': 'invitee' } });
  const page = await context.newPage();
  await page.goto(`${base}/auth/confirm`);
  await page.getByLabel(/Invitation code/).fill(invitation);
  await page.getByRole('button', { name: 'Open workspaces' }).click();
  await page.waitForURL('**/workspaces/demo/issues');
  assert.equal((await page.request.get(`${base}/workspaces/other/issue_label`)).status(), 404);

  await page.goto(collection);
  const csrf = await page.locator('form[action$="/issue_label"] input[name="csrf"]').inputValue();
  const ownerUrl = collection + '/owner-record';
  await page.getByRole('link', { name: 'owner-record' }).click();
  await page.getByText('<em>owner</em>', { exact: true }).waitFor();
  assert.equal(await page.getByRole('button', { name: 'Save record' }).count(), 0);
  assert.equal((await page.request.post(ownerUrl, { headers: { Origin: base },
    form: { csrf, title: 'Denied', rank: '0', active: 'false' } })).status(), 404);

  await page.goto(collection);
  await page.getByLabel('Resource identifier').fill('mine');
  await page.getByLabel('Title').fill('My first label');
  await page.getByLabel('Rank').fill('17');
  await page.getByLabel('Active').selectOption('true');
  await page.getByRole('button', { name: 'Create record' }).click();
  await page.waitForURL(collection + '/mine');
  assert.equal(await page.getByLabel('Active').inputValue(), 'true');
  await page.getByLabel('Title').fill('Updated <label>');
  await page.getByLabel('Active').selectOption('false');
  const saved = page.waitForResponse(response => response.url() === collection + '/mine' &&
    response.request().method() === 'GET');
  await page.getByRole('button', { name: 'Save record' }).click();
  assert.equal((await saved).status(), 200);
  assert.equal(await page.getByLabel('Title').inputValue(), 'Updated <label>');
  const result = await fetch(api + '/mine', { headers: { Authorization: `Bearer ${owner}` } });
  assert.deepEqual(await result.json(), { workspace_id: 'demo', resource_id: 'mine',
    title: 'Updated <label>', rank: 17, active: false });
  await page.getByRole('button', { name: 'Delete record' }).click();
  await page.waitForURL(collection);
  assert.equal((await page.request.get(collection + '/mine')).status(), 404);
  console.log('Generated CRUD in Chromium: escaped views, workspace and role denials, create, update and delete pass');
} finally {
  if (browser) await browser.close();
  if (server && server.exitCode === null) {
    server.kill('SIGTERM');
    await new Promise(resolve => server.once('exit', resolve));
  }
  await rm(directory, { recursive: true, force: true });
}
