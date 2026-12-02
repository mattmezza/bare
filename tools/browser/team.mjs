import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { mkdir, mkdtemp, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { chromium } from 'playwright';

const app = resolve(process.argv[2] ?? 'build/browser/app');
const directory = await mkdtemp(join(tmpdir(), 'bare-browser-'));
const files = join(directory, 'files');
await mkdir(files, { mode: 0o700 });
const environment = { ...process.env, BARE_DB: join(directory, 'app.db'),
  BARE_LISTEN: '127.0.0.1:0', BARE_INSECURE_LOOPBACK: '1', BARE_LOG_REQUESTS: '0', BARE_ADMIN: '1',
  BARE_ACCOUNT_LINK: '1', BARE_FILE_DIR: files };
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
  const fileApi = `${base}/api/workspaces/acme/files`;
  const seededFile = await fetch(fileApi + '/owner-file', { method: 'PUT',
    headers: { Origin: base, Authorization: `Bearer ${key}`, 'Content-Type': 'application/octet-stream' },
    body: Buffer.from([1, 0, 2]),
  });
  assert.equal(seededFile.status, 200, await seededFile.text());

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

  const filePage = `${base}/workspaces/acme/files`;
  await page.getByRole('link', { name: 'Files', exact: true }).click();
  await page.waitForURL(filePage);
  assert.equal((await page.request.get(`${base}/workspaces/other/files`)).status(), 404);
  await page.getByRole('link', { name: 'Download owner-file' }).waitFor();
  assert.equal(await page.getByRole('button', { name: 'Delete owner-file' }).count(), 0);
  const csrf = await page.locator('#file-upload input[name="csrf"]').inputValue();
  assert.equal((await page.request.post(filePage + '/owner-file/delete',
    { headers: { Origin: base }, form: { csrf } })).status(), 404);
  assert.equal((await page.request.put(filePage + '/missing-csrf', { data: Buffer.from([5, 0, 9]),
    headers: { Origin: base, 'Content-Type': 'application/octet-stream' } })).status(), 403);
  assert.equal((await page.request.put(filePage + '/wrong-origin', { data: Buffer.from([5, 0, 9]),
    headers: { Origin: 'https://other.invalid', 'Content-Type': 'application/octet-stream', 'X-CSRF-Token': csrf },
  })).status(), 403);
  const formFile = { name: 'fixture.dat', mimeType: 'application/octet-stream',
    buffer: Buffer.from([5, 0, 9]) };
  assert.equal((await page.request.post(filePage, { headers: { Origin: 'https://other.invalid' },
    multipart: { csrf, file_id: 'wrong-origin', upload: formFile } })).status(), 403);
  assert.equal((await page.request.post(filePage, { headers: { Origin: base },
    multipart: { csrf: 'forged', file_id: 'wrong-csrf', upload: formFile } })).status(), 403);
  const prefix = '--example\r\nContent-Disposition: form-data; name="file_id"\r\n\r\n';
  const malformed = await page.request.post(filePage, {
    headers: { Origin: base, 'Content-Type': 'multipart/form-data; boundary="example"' },
    data: prefix + 'bad\r\n' + prefix + 'bad\r\n--example--\r\n',
  });
  assert.equal(malformed.status(), 422);
  const truncated = await page.request.post(filePage, {
    headers: { Origin: base, 'Content-Type': 'multipart/form-data; boundary=example' },
    data: prefix + 'incomplete',
  });
  assert.equal(truncated.status(), 422);
  const tooBig = await page.request.post(filePage, {
    headers: { Origin: base }, multipart: { csrf, file_id: 'oversize',
      upload: { ...formFile, buffer: Buffer.alloc(8 * 1024 * 1024 + 1) } },
  });
  assert.equal(tooBig.status(), 413);
  assert.match(await tooBig.text(), /upload exceeds the size limit/);
  const bytes = Buffer.alloc(160 * 1024);
  for (let i = 0; i < bytes.length; i++) bytes[i] = i % 251;
  await page.getByLabel('File identifier').fill('browser-file');
  await page.getByLabel('Choose a file').setInputFiles({ name: 'fixture.dat',
    mimeType: 'application/octet-stream', buffer: bytes });
  await page.getByRole('button', { name: 'Upload file' }).click();
  await page.getByRole('link', { name: 'Download browser-file' }).waitFor();
  const metadata = await fetch(fileApi + '/browser-file', { headers: { Authorization: `Bearer ${key}` } });
  assert.equal((await metadata.json()).bytes, bytes.length);
  const downloading = page.waitForEvent('download');
  await page.getByRole('link', { name: 'Download browser-file' }).click();
  const download = await downloading;
  assert.equal(download.suggestedFilename(), 'browser-file.bin');
  assert.deepEqual(await readFile(await download.path()), bytes);
  await page.getByRole('button', { name: 'Delete browser-file' }).click();
  await page.getByRole('link', { name: 'Download browser-file' }).waitFor({ state: 'detached' });
  assert.equal((await page.request.get(filePage + '/browser-file/download')).status(), 404);
  await page.getByRole('link', { name: 'Workspace issues' }).click();
  await page.waitForURL('**/workspaces/acme/issues');

  await page.getByLabel('Issue identifier').fill('mine');
  await page.getByLabel('Title', { exact: true }).fill('First title');
  await page.getByRole('button', { name: 'Create issue' }).click();
  await page.waitForURL('**/workspaces/acme/issues/mine');
  await page.getByRole('heading', { name: 'First title' }).waitFor();
  await page.getByLabel('Title').fill('   ');
  const invalid = page.waitForResponse(response => response.request().method() === 'POST' &&
    response.url().endsWith('/issues/mine'));
  await page.getByRole('button', { name: 'Save issue' }).click();
  assert.equal((await invalid).status(), 422);
  await page.getByRole('alert').getByText('Enter a title', { exact: false }).waitFor();

  const stale = await context.newPage();
  await stale.goto(page.url());
  await stale.getByLabel('Title').fill('Stale draft');
  await page.getByLabel('Title').fill('Updated <title>');
  await page.getByRole('button', { name: 'Save issue' }).click();
  await page.getByRole('heading', { name: 'Updated <title>' }).waitFor();
  const staleReply = stale.waitForResponse(response => response.request().method() === 'POST' &&
    response.url().endsWith('/issues/mine'));
  await stale.getByRole('button', { name: 'Save issue' }).click();
  assert.equal((await staleReply).status(), 412);
  await stale.getByRole('alert').getByText('Review the current title', { exact: false }).waitFor();
  await stale.getByRole('heading', { name: 'Updated <title>' }).waitFor();
  await stale.close();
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
  console.log('Chromium: invitation, tenant scope, file transfers, htmx edits, history, operator console, identity linking and expiry pass');
} finally {
  if (browser) await browser.close();
  if (server && server.exitCode === null) {
    server.kill('SIGTERM');
    await new Promise(resolve => server.once('exit', resolve));
  }
  await rm(directory, { recursive: true, force: true });
}
