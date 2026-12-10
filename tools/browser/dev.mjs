import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { appendFile, mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { chromium } from 'playwright';

const bare = resolve(process.argv[2] ?? 'build/bare');
const directory = await mkdtemp(join(tmpdir(), 'bare-dev-test-'));
const project = join(directory, 'project');
const database = join(directory, 'app.db');
const env = { ...process.env, BARE_DB: database, BARE_LISTEN: '127.0.0.1:0',
  BARE_INSECURE_LOOPBACK: '1', BARE_LOG_REQUESTS: '0' };
const run = (command, args, cwd) => {
  const result = spawnSync(command, args, { cwd, env, encoding: 'utf8', timeout: 180000 });
  assert.equal(result.status, 0, result.error ?? result.stderr);
};
const wait = async condition => {
  const end = Date.now() + 20000;
  while (Date.now() < end) {
    if (await condition()) return;
    await new Promise(resolve => setTimeout(resolve, 100));
  }
  throw new Error('Timed out waiting for dev change');
};

let supervisor;
let browser;
let logs = '';
try {
  run(bare, ['new', project, '--starter', 'team'], directory);
  run(bare, ['build'], project);
  run(join(project, 'build/app'), ['migrate', 'apply'], project);
  const frontend = join(project, 'pwa', 'nested');
  await mkdir(frontend, { recursive: true });
  const component = join(frontend, 'Example.svelte');
  await writeFile(component, '<p>Before</p>\n');
  supervisor = spawn(bare, ['dev', '--watch', 'pwa/**/*.svelte', '--watch', 'pwa/**/*.js'],
    { cwd: project, env, stdio: ['ignore', 'pipe', 'pipe'] });
  supervisor.stdout.on('data', bytes => { logs += bytes; });
  supervisor.stderr.on('data', bytes => { logs += bytes; });
  const end = Date.now() + 180000;
  let base;
  while (!base && Date.now() < end && supervisor.exitCode === null) {
    base = logs.match(/listening (http:\/\/127\.0\.0\.1:\d+)/)?.[1];
    if (!base) await new Promise(resolve => setTimeout(resolve, 100));
  }
  assert(base, logs);
  browser = await chromium.launch();
  const page = await browser.newPage();
  await page.goto(`${base}/sign-in`);
  assert.equal((await fetch(`${base}/__bare/events`)).status, 403);
  await page.getByRole('heading', { name: 'Sign in', exact: true }).waitFor();
  const template = join(project, 'templates/sign_in.html');
  await writeFile(template, (await readFile(template, 'utf8')).replace('>Sign in</h1>', '>Asset refresh</h1>'));
  await page.getByRole('heading', { name: 'Asset refresh' }).waitFor({ timeout: 20000 });
  assert.equal((logs.match(/^listening /gm) ?? []).length, 1);

  const css = join(project, 'assets/app.css');
  await appendFile(css, '\nbody { --bare-dev-test: 314; }\n');
  await wait(async () => (await (await fetch(`${base}/assets/app.css`)).text()).includes('--bare-dev-test:314'));
  assert.equal((logs.match(/^listening /gm) ?? []).length, 1);

  const source = join(project, 'routes.c');
  const original = await readFile(source, 'utf8');
  await appendFile(source, '\nthis_is_a_compile_error\n');
  await wait(() => logs.includes('Build failed. Waiting for another edit.'));
  assert.equal((await fetch(`${base}/health/live`)).status, 200);
  assert.equal((logs.match(/^listening /gm) ?? []).length, 1);
  await writeFile(source, original.replace('BARE_STR("alive")', 'BARE_STR("recovered")'));
  await wait(async () => {
    try { return (await (await fetch(`${base}/health/live`)).json()).status === 'recovered'; }
    catch { return false; }
  });
  await wait(() => (logs.match(/^Reload generation /gm) ?? []).length === 3);
  assert.equal((logs.match(/^listening /gm) ?? []).length, 2);

  const mail = join(project, 'mail_templates/invitation/en/text.txt');
  const originalMail = await readFile(mail, 'utf8');
  await appendFile(mail, '\n{{missing_field}}\n');
  await wait(() => logs.includes('mail_templates/invitation/en: could not render the preview'));
  assert.equal((await (await fetch(`${base}/health/live`)).json()).status, 'recovered');
  assert.equal((logs.match(/^listening /gm) ?? []).length, 2);
  await writeFile(mail, `${originalMail}\nPreview fixture updated.\n`);
  await wait(() => (logs.match(/^Reload generation /gm) ?? []).length === 4);
  assert.equal((logs.match(/^listening /gm) ?? []).length, 3);
  const preview = spawnSync(join(project, 'build/dev/compile/app'),
    ['mail', 'preview', 'invitation', 'en', 'text'], { cwd: project, env, encoding: 'utf8', timeout: 5000 });
  assert.equal(preview.status, 0, preview.stderr);
  assert.match(preview.stdout, /Preview fixture updated/);

  await writeFile(component, '<p>After</p>\n');
  await wait(() => (logs.match(/^Reload generation /gm) ?? []).length === 5);
  const script = join(frontend, 'entry.js');
  await writeFile(script, 'export const ready = true;\n');
  await wait(() => (logs.match(/^Reload generation /gm) ?? []).length === 6);
  await rm(script);
  await wait(() => (logs.match(/^Reload generation /gm) ?? []).length === 7);
  assert.equal((logs.match(/^listening /gm) ?? []).length, 6);
  assert.equal((await (await fetch(`${base}/health/live`)).json()).status, 'recovered');
  console.log('Dev: authenticated SSE, web assets, C rebuilds, mail templates and extra source globs pass with last-good recovery');
} catch (error) {
  console.error(logs.slice(-14000));
  throw error;
} finally {
  if (browser) await browser.close();
  if (supervisor && supervisor.exitCode === null) {
    supervisor.kill('SIGTERM');
    await new Promise(resolve => supervisor.once('exit', resolve));
  }
  await rm(directory, { recursive: true, force: true });
}
