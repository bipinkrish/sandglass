#!/usr/bin/env node
// Renders the explainer videos with headless Chrome and ffmpeg (both must be
// installed; nothing else is needed). From the project folder:
//
//   node assets/video/render.mjs 1          # assets/video/what-it-does.mp4 + .png poster
//   node assets/video/render.mjs 2          # assets/video/how-it-works.mp4 + .png poster
//   node assets/video/render.mjs 1 --poster   # only the poster
//   node assets/video/render.mjs 1 --audio    # only redo the sound of the existing MP4
//   node assets/video/render.mjs 1 --still 3,12.5 /tmp/f   # /tmp/f-3.png, /tmp/f-12.5.png
//
// To watch one without rendering, open assets/video/player.html?part=1 in a browser.
// CHROME=/path/to/chrome overrides where Chrome is looked for.

import { spawn } from 'node:child_process';
import { mkdtempSync, writeFileSync, rmSync, renameSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, dirname } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { openChrome, sleep } from '../chrome.mjs';
import { renderAudio } from './sound.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const [part = '1', flag, times, prefix] = process.argv.slice(2);
const FPS = 30;
const profile = mkdtempSync(join(tmpdir(), 'sg-video-'));   // for the sound
const { send, evaluate, size, screenshot, close } = await openChrome();

try {
  await send('Page.navigate', { url: pathToFileURL(join(here, 'player.html')).href + `?part=${part}&render` });
  for (let i = 0; i < 150; i++) {
    if (await evaluate("document.readyState === 'complete' && typeof draw === 'function'").catch(() => false)) break;
    await sleep(100);
  }
  await evaluate('document.fonts.ready.then(() => true)');
  const { name, duration, poster, cues } = await evaluate('({ name: PART.name, duration: PART.duration, poster: PART.poster, cues: PART.sounds() })');
  const mp4 = join(here, `${name}.mp4`);
  const wav = join(profile, 'sound.wav');
  const ffmpeg = args => spawn('ffmpeg', ['-y', '-loglevel', 'error', ...args], { stdio: ['pipe', 'inherit', 'inherit'] });
  const done = ff => new Promise((res, rej) => ff.on('close', c => (c ? rej(new Error('ffmpeg failed')) : res())));
  const AUDIO = ['-c:a', 'aac', '-b:a', '160k', '-shortest', '-movflags', '+faststart'];
  const shot = async t => {
    await evaluate(`draw(${t})`);
    return screenshot();
  };

  const posterOnly = async () => {
    await size(1920, 1080, 0.5);
    await evaluate(`draw(${poster}); document.getElementById('v').insertAdjacentHTML('beforeend', playBadge())`);
    writeFileSync(join(here, `${name}.png`), await screenshot());
  };

  if (flag === '--poster') {
    await posterOnly();
  } else if (flag === '--audio') {
    writeFileSync(wav, renderAudio(cues, duration));
    const tmp = mp4.replace(/\.mp4$/, '.tmp.mp4');
    await done(ffmpeg(['-i', mp4, '-i', wav, '-map', '0:v', '-map', '1:a', '-c:v', 'copy', ...AUDIO, tmp]));
    renameSync(tmp, mp4);
    console.log(mp4);
  } else if (flag === '--still') {
    for (const t of times.split(',')) writeFileSync(`${prefix}-${t}.png`, await shot(+t));
  } else {
    writeFileSync(wav, renderAudio(cues, duration));
    const ff = ffmpeg(['-f', 'image2pipe', '-framerate', String(FPS), '-i', '-', '-i', wav, '-map', '0:v', '-map', '1:a',
      '-c:v', 'libx264', '-preset', 'slow', '-crf', '20', '-pix_fmt', 'yuv420p', ...AUDIO, mp4]);
    const frames = Math.round(duration * FPS);
    for (let i = 0; i < frames; i++) {
      const png = await shot(i / FPS);
      if (!ff.stdin.write(png)) await new Promise(r => ff.stdin.once('drain', r));
      if (i % 300 === 0) console.log(`${name}: ${i}/${frames}`);
    }
    ff.stdin.end();
    await done(ff);
    await posterOnly();   // a smaller still for the README
    console.log(mp4);
  }
} finally {
  await close();
  rmSync(profile, { recursive: true, force: true });
}
