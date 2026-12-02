import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { chromium } from 'playwright';

const app = resolve(process.argv[2] ?? 'build/browser/app');
const directory = await mkdtemp(join(tmpdir(), 'bare-browser-'));
const environment = { ...process.env, BARE_DB: join(directory, 'app.db'),
  BARE_LISTEN: '127.0.0.1:0', BARE_INSECURE_LOOPBACK: '1', BARE_LOG_REQUESTS: '0', BARE_ADMIN: '1',
  BARE_ACCOUNT_LINK: '1' };
const run = (...args) => {
  const result = spawnSync(app, args, { env: environment, encoding: 'utf8' });
  assert.equal(result.status, 0, result.stderr);
  return result.stdout.trim();
};

let server;
let browser;
try {
  run('migrate', 'apply');
  run('bootstrap', 'acme', 'Acme', 'https://fixture.invalid', 'owner', 'owner@example.test');
  run('bootstrap', 'other', 'Other workspace', 'https://fixture.invalid', 'other', 'other@example.test');
  const invitation = run('invite', 'acme', 'invitee@example.test', 'member');
  const key = run('token', 'acme', '1');
  server = spawn(app, ['serve'], { env: environment, stdio: ['ignore', 'pipe', 'inherit'] });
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
  const seed = await fetch(`${base}/api/workspaces/acme/issues`, { method: 'POST',
    headers: { Origin: base, Authorization: `Bearer ${key}`, 'Content-Type': 'application/json' },
    body: JSON.stringify({ issue_id: 'owner-draft', title: 'Confidential owner issue', private: true }),
  });
  assert.equal(seed.status, 200, await seed.text());

  browser = await chromium.launch({ headless: true });
  const context = await browser.newContext({ extraHTTPHeaders: { 'X-Test-Identity': 'invitee' } });
  const page = await context.newPage();
  await page.goto(`${base}/auth/confirm`);
  await page.getByRole('heading', { name: 'Continue as invitee@example.test' }).waitFor();
  await page.getByLabel(/Invitation code/).fill(invitation);
  await page.getByRole('button', { name: 'Open workspaces' }).click();
  await page.waitForURL('**/workspaces/acme/issues');
  assert.equal(await page.getByText('Confidential owner issue').count(), 0);
  assert.equal((await page.request.get(`${base}/workspaces/other/issues`)).status(), 404);

  await page.getByLabel('Issue identifier').fill('mine');
  await page.getByLabel('Title').fill('First title');
  await page.getByRole('button', { name: 'Create issue' }).click();
  await page.waitForURL('**/workspaces/acme/issues/mine');
  await page.getByRole('heading', { name: 'First title' }).waitFor();
  await page.getByLabel('Title').fill('   ');
  const invalid = page.waitForResponse(response => response.request().method() === 'POST' &&
    response.url().endsWith('/issues/mine'));
  await page.getByRole('button', { name: 'Save issue' }).click();
  assert.equal((await invalid).status(), 422);
  await page.getByRole('alert').getByText('Enter a title', { exact: false }).waitFor();

  await page.getByLabel('Title').fill('Updated <title>');
  await page.getByRole('button', { name: 'Save issue' }).click();
  await page.getByRole('heading', { name: 'Updated <title>' }).waitFor();
  assert.equal(await page.locator('#issue-editor').count(), 1);
  await page.getByRole('link', { name: 'Workspaces' }).click();
  await page.waitForURL(`${base}/`);
  await page.getByRole('link', { name: 'Acme' }).click();
  await page.waitForURL('**/workspaces/acme/issues');
  await page.getByRole('link', { name: 'Updated <title>' }).click();
  await page.waitForURL('**/workspaces/acme/issues/mine');
  await page.goBack();
  await page.getByRole('heading', { name: 'Issues', exact: true }).waitFor();
  await page.goForward();
  await page.getByRole('heading', { name: 'Updated <title>' }).waitFor();
  await page.reload();
  await page.getByRole('heading', { name: 'Updated <title>' }).waitFor();

  assert.equal((await page.request.get(`${base}/admin`)).status(), 404);
  run('admin', 'grant', '3');
  await page.goto(`${base}/admin`);
  await page.getByText('Operator console').waitFor();
  await page.getByRole('link', { name: 'Requests' }).click();
  await page.getByRole('heading', { name: 'Recent requests' }).waitFor();
  const traces = page.locator('tbody');
  assert.ok((await traces.textContent()).includes('/workspaces/{workspace_id}/issues/{issue_id}'));
  assert.ok(!(await traces.textContent()).includes('/issues/mine'));
  await page.getByRole('link', { name: 'Jobs' }).click();
  await page.getByRole('heading', { name: 'Jobs' }).waitFor();
  const refreshed = page.waitForResponse(response => response.url().endsWith('/admin/jobs'));
  await page.getByRole('button', { name: 'Refresh' }).click();
  assert.equal((await refreshed).status(), 200);
  await page.locator('#job-activity').waitFor();
  run('admin', 'revoke', '3');
  assert.equal((await page.request.get(`${base}/admin`)).status(), 404);
  const previous = (await context.cookies()).find(entry => entry.name === 'bare_session');
  await page.getByRole('link', { name: 'Account' }).click();
  await page.getByRole('link', { name: 'Verify another identity' }).waitFor();
  assert.equal((await page.request.get(`${base}/auth/link/confirm`)).status(), 403);
  await context.setExtraHTTPHeaders({ 'X-Test-Identity': 'linked' });
  await page.goto(`${base}/auth/link/confirm`);
  await page.getByRole('heading', { name: 'Link second@example.test' }).waitFor();
  await page.getByRole('button', { name: 'Link identity' }).click();
  await page.waitForURL(`${base}/account`);
  assert.notEqual((await context.cookies()).find(entry => entry.name === 'bare_session').value, previous.value);
  await context.addCookies([previous]);
  assert.equal((await page.request.get(`${base}/account`, { maxRedirects: 0 })).status(), 303);
  await context.clearCookies();
  await context.setExtraHTTPHeaders({ 'X-Test-Identity': 'invitee' });
  await page.goto(`${base}/auth/confirm`);
  await page.getByRole('button', { name: 'Open workspaces' }).click();
  await page.waitForURL('**/workspaces/acme/issues');
  await page.goto(`${base}/workspaces/acme/issues/mine`);

  await context.clearCookies();
  await page.getByLabel('Title').fill('Expired edit');
  await page.getByRole('button', { name: 'Save issue' }).click();
  await page.waitForURL('**/sign-in');
  await page.getByRole('heading', { name: 'Sign in' }).waitFor();
  console.log('Chromium: invitation, tenant scope, navigation, htmx edits, history, operator console, identity linking and expiry pass');
} finally {
  if (browser) await browser.close();
  if (server && server.exitCode === null) {
    server.kill('SIGTERM');
    await new Promise(resolve => server.once('exit', resolve));
  }
  await rm(directory, { recursive: true, force: true });
}
