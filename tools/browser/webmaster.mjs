import assert from 'node:assert/strict';
import { execFileSync, spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { chromium } from 'playwright';

const bare = resolve(process.argv[2] ?? 'build/bare');
const directory = await mkdtemp(join(tmpdir(), 'bare-webmaster-'));
const project = join(directory, 'studio');
const env = { ...process.env, BARE_LISTEN: '127.0.0.1:0', BARE_DB: join(directory, 'app.db') };
const run = (program, args, cwd) =>
  execFileSync(program, args, { cwd, env, stdio: 'inherit', timeout: 180000 });

let server;
let browser;
let logs = '';
try {
  run(bare, ['new', project, '--starter', 'webmaster'], directory);
  run(bare, ['test'], project);
  run(join(project, 'build/app'), ['migrate', 'apply'], project);
  server = spawn(bare, ['dev'], { cwd: project, env, stdio: ['ignore', 'pipe', 'pipe'] });
  server.stdout.on('data', data => { logs += data; });
  server.stderr.on('data', data => { logs += data; });
  const readyBy = Date.now() + 90000;
  let base;
  while (!base && Date.now() < readyBy && server.exitCode === null) {
    base = logs.match(/^listening (http:\/\/127\.0\.0\.1:\d+)/m)?.[1];
    if (!base) await new Promise(resolve => setTimeout(resolve, 100));
  }
  assert(base, 'Webmaster did not start');
  assert.equal((await fetch(`${base}/__bare/events`)).status, 403);

  browser = await chromium.launch();
  const page = await browser.newPage();
  const errors = [];
  page.on('pageerror', error => errors.push(error.message));
  await page.goto(base);
  const about = page.getByRole('button', { name: 'How this page works' });
  await about.click();
  await page.locator('#about-this-demo').waitFor({ state: 'visible' });
  assert.equal(await about.getAttribute('aria-expanded'), 'true');

  const fragment = page.waitForResponse(reply => reply.url() === `${base}/welcome`);
  await page.getByRole('link', { name: 'Refresh from SQLite' }).click();
  const reply = await fragment;
  assert.equal(reply.status(), 200);
  const html = await reply.text();
  assert.match(html, /This text came from SQLite/);
  assert(!html.includes('<!doctype'));
  assert.equal(page.url(), `${base}/`);
  assert(await page.locator('#about-this-demo').isVisible());

  const template = join(project, 'templates/home.html');
  await writeFile(template, (await readFile(template, 'utf8')).replace('Your bare site', 'New browser generation'));
  await page.getByRole('heading', { name: 'New browser generation' }).waitFor({ timeout: 20000 });
  assert.equal((logs.match(/^listening /gm) ?? []).length, 1);
  assert.deepEqual(errors, []);
  console.log('Webmaster: embedded Alpine and htmx, SQLite fragments, and template reload pass');
} catch (error) {
  console.error(logs.slice(-10000));
  throw error;
} finally {
  if (browser) await browser.close();
  if (server && server.exitCode === null) {
    const stopped = once(server, 'exit');
    server.kill('SIGTERM');
    await stopped;
  }
  await rm(directory, { recursive: true, force: true });
}
