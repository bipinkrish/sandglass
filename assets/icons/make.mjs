#!/usr/bin/env node
// Makes the icon files from the SVGs in assets/, with headless Chrome:
//
//   sandglass.icns   Sandglass.app's own icon (macOS)
//   sand-file.icns   the .sand file icon on macOS (Sandglass.app declares it)
//   sandglass.ico    sandglass.exe's icon (Windows, built in by windres)
//   sand-file.ico    the .sand file icon on Windows ('sandglass register')
//
// Linux uses assets/sand-file.svg as it is. The results are kept in git, so a
// build does not need Chrome; run this again after changing an SVG:
//
//   node assets/icons/make.mjs          (on macOS: iconutil makes the .icns)

import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, writeFileSync, rmSync, mkdirSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { openChrome } from '../chrome.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const svg = name => readFileSync(join(here, '..', name), 'utf8');
const LOGO = svg('sandglass.svg'), SMALL = svg('sandglass-small.svg'), FILE = svg('sand-file.svg');
const NOTEXT = FILE.replace(/<text[\s\S]*?<\/text>/, '');   // ".sand" is unreadable at 32 px and below

const work = mkdtempSync(join(tmpdir(), 'sg-icons-'));
const page = await openChrome({ width: 1024, height: 1024 });
await page.send('Emulation.setDefaultBackgroundColorOverride', { color: { r: 0, g: 0, b: 0, a: 0 } });

// The SVG drawn at px x px. app: on macOS's icon grid, the tile is 824 of 1024
// with a soft shadow under it, like the system's own icons.
async function png(source, px, { app = false } = {}) {
  await page.size(px, px);
  const k = px / 1024;
  const style = app
    ? `position:absolute;left:${100 * k}px;top:${100 * k}px;width:${824 * k}px;height:${824 * k}px;` +
      `filter:drop-shadow(0 ${10 * k}px ${12 * k}px rgba(43,31,102,.32))`
    : `position:absolute;left:0;top:0;width:${px}px;height:${px}px`;
  await page.evaluate(`(() => {
    document.documentElement.style.background = 'transparent';
    document.body.style.cssText = 'margin:0;background:transparent';
    document.body.innerHTML = ${JSON.stringify(`<div style="${style}">${source}</div>`)};
    const s = document.querySelector('svg');
    s.setAttribute('width', '100%'); s.setAttribute('height', '100%');
    return document.fonts.ready.then(() => true);
  })()`);
  return page.screenshot();
}

// macOS: an .iconset folder of 16 to 1024 px, then iconutil.
async function icns(out, pick) {
  const set = join(work, out.replace(/\.icns$/, '.iconset'));
  mkdirSync(set);
  for (const base of [16, 32, 128, 256, 512])
    for (const scale of [1, 2]) {
      const px = base * scale, [source, opt] = pick(px);
      writeFileSync(join(set, `icon_${base}x${base}${scale > 1 ? '@2x' : ''}.png`), await png(source, px, opt));
    }
  if (process.platform === 'darwin') execFileSync('iconutil', ['-c', 'icns', set, '-o', join(here, out)]);
  else console.log(`${out}: skipped (iconutil is macOS only)`);
}

// Windows: an .ico holding PNGs (Vista and later read them at every size).
async function ico(out, pick) {
  const sizes = [16, 20, 24, 32, 40, 48, 64, 256];
  const images = [];
  for (const px of sizes) { const [source, opt] = pick(px); images.push(await png(source, px, opt)); }
  const head = Buffer.alloc(6 + 16 * sizes.length);
  head.writeUInt16LE(0, 0); head.writeUInt16LE(1, 2); head.writeUInt16LE(sizes.length, 4);
  let at = head.length;
  sizes.forEach((px, i) => {
    const e = 6 + 16 * i;
    head.writeUInt8(px & 255, e); head.writeUInt8(px & 255, e + 1);   // 0 means 256
    head.writeUInt16LE(1, e + 4); head.writeUInt16LE(32, e + 6);
    head.writeUInt32LE(images[i].length, e + 8); head.writeUInt32LE(at, e + 12);
    at += images[i].length;
  });
  writeFileSync(join(here, out), Buffer.concat([head, ...images]));
}

try {
  await icns('sandglass.icns', px => [px <= 32 ? SMALL : LOGO, { app: true }]);
  await icns('sand-file.icns', px => [px <= 32 ? NOTEXT : FILE]);
  await ico('sandglass.ico', px => [px <= 32 ? SMALL : LOGO]);
  await ico('sand-file.ico', px => [px <= 32 ? NOTEXT : FILE]);
  console.log('made', ['sandglass.icns', 'sand-file.icns', 'sandglass.ico', 'sand-file.ico'].map(f => join(here, f)).join('\n     '));
} finally {
  await page.close();
  rmSync(work, { recursive: true, force: true });
}
