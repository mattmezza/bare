import { execFileSync } from 'node:child_process';
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { chromium } from 'playwright';

const assets = new URL('../../docs/assets/', import.meta.url);
const asset = (name) => new URL(name, assets);
const mark = (await readFile(asset('bare-mark.svg'))).toString('base64');
const logo = `data:image/svg+xml;base64,${mark}`;
const fonts = await Promise.all(['geist', 'geist-mono'].map(async (name) =>
  `data:font/woff2;base64,${(await readFile(asset(`fonts/${name}.woff2`))).toString('base64')}`));
const css = (await readFile(asset('reading.css'), 'utf8'))
  .replaceAll('fonts/geist.woff2', fonts[0]).replaceAll('fonts/geist-mono.woff2', fonts[1]);

const browser = await chromium.launch();
try {
  const page = await browser.newPage({ viewport: { width: 1200, height: 630 } });
  await page.setContent(`<!doctype html><meta charset="utf-8">
    <style>
      ${css}
      * { box-sizing: border-box; }
      body { margin: 0; font-family: Geist, sans-serif; }
      .home-hero {
        min-height: 100vh; border: 0; border-radius: 0; padding: 0 82px;
        grid-template-columns: 1.22fr 1fr;
      }
      .card-brand { display: flex; align-items: center; gap: 12px; margin-bottom: 25px; }
      .card-brand strong { font-size: 38px; font-weight: 745; letter-spacing: -.065em; }
      .hero-copy h1 { max-width: none; font-size: 68px; letter-spacing: -.073em; margin-bottom: 16px; }
      .hero-copy p { font: 450 18px/1.5 var(--mono); max-width: none; margin: 0; }
      .hero-stage { width: 440px; }
      .home-hero .stage-logo { transition: none; }
      .home-hero:hover .stage-logo { --z: -2%; }
      @media (max-height: 500px) {
        .card-brand { margin-bottom: 17px; }
        .hero-copy h1 { font-size: 61px; margin-bottom: 12px; }
        .hero-stage { width: 375px; }
      }
    </style>
    <main class="home-hero">
      <div class="hero-copy">
        <div class="card-brand"><img src="${logo}" width="48" height="48" alt=""><strong>bare</strong></div>
        <h1>Build web apps<br><em>in C.</em></h1>
        <p>SQLite · htmx · Native embedding</p>
      </div>
      <div class="hero-stage" aria-hidden="true">
        <div class="stage-orbit stage-orbit-wide"></div>
        <div class="stage-orbit stage-orbit-inner"></div>
        <div class="stage-layer stage-deep"></div>
        <div class="stage-layer stage-mid"></div>
        <div class="stage-logo"><img src="${logo}" alt=""></div>
      </div>
    </main>`);
  await page.evaluate(() => document.fonts.ready);
  for (const [height, name, quality] of [
    [630, 'social-card.jpg', '89'],
    [415, 'bare-banner.webp', '87'],
  ]) {
    await page.setViewportSize({ width: 1200, height });
    const png = await page.screenshot({ animations: 'disabled' });
    execFileSync('magick', ['png:-', '-strip', '-quality', quality, fileURLToPath(asset(name))], { input: png });
  }
} finally {
  await browser.close();
}
