'use strict';
// Video 2: how sandglass works, for developers. About a minute and a half.

(function () {
  // Starts complete, so the first frame doubles as the video's preview.
  function title(t) {
    return grp(
      hourglass({ x: 960, y: 390, s: 1.1, top: 0.6, bot: 0.35, flow: t }) +
      txt(960, 690, 'how sandglass works', { size: 104 }) +
      txt(960, 770, 'for developers', { size: 44, weight: 600, o: 0.85 }),
      { o: 1 - seg(t, 4.1, 4.6) });
  }

  // The format: a signature, then frames; one frame opened up.
  function format(t) {
    const o = vis(t, 4.6, 15.6, 0.45);
    if (o <= 0) return '';
    let s = caption(t, 4.8, 15.4, 'an archive is a stack of frames');
    const y = 340, h = 100, fx = i => 486 + i * 296;
    s += frame(250, y, 220, h, 'SANDGLS', { o: seg(t, 5.0, 5.4), fill: 'rgba(255,255,255,0.35)', tc: C.white, size: 34 });
    for (let i = 0; i < 4; i++) {
      const k = out(seg(t, 5.5 + i * 0.55, 6.0 + i * 0.55));
      s += frame(fx(i) + 300 * (1 - k), y, 280, h, 'frame ' + (i + 1), { o: k, fill: i === 3 && t > 8.3 ? C.white : 'rgba(255,255,255,0.8)' });
    }
    const z = ease(seg(t, 8.3, 9.2));
    if (z > 0) {
      const bx = 260, bw = 1400, by = 590, bh = 120;
      s += `<path d="M${fx(3)} ${y + h}L${bx} ${by}M${fx(3) + 280} ${y + h}L${bx + bw} ${by}" stroke="#fff" stroke-opacity="${(0.5 * z).toFixed(3)}" stroke-width="3" fill="none"/>`;
      const parts = [['header', 230, '24 bytes'], ['manifest', 350, 'paths, sizes, modes'], ['data', 580, 'zstd · LZMA2 · zlib · bzip2'], ['trailer', 240, 'crc32 · length']];
      let px = bx;
      parts.forEach(([name, w, sub], i) => {
        const k = seg(t, 9.0 + i * 0.35, 9.4 + i * 0.35);
        s += grp(box(px + 5, by, w - 10, bh, { r: 22, fill: i === 2 ? C.white : 'rgba(255,255,255,0.78)' }) +
          txt(px + w / 2, by + bh / 2 + 13, name, { size: 38, fill: C.deep, font: MONO, weight: 600 }) +
          txt(px + w / 2, by + bh + 58, sub, { size: 30, weight: 600, o: 0.92 }), { o: k });
        px += w;
      });
    }
    s += note(t, 11.4, 15.4, 'its length is at both ends: walk it either way', { y: 930 });
    return grp(s, { o });
  }

  // Pack: copy files into a block, compress and check it, append, fsync, only then delete.
  const NAMES = ['notes.txt', 'song.mp3', 'main.c', 'util.c', 'logo.svg', 'todo.md'];
  const FX = 380, ST = [880, 560], SX = 1520, SW = 300, SH = 64;
  const chipY = i => 380 + i * 82;
  const slotY = i => 820 - SH - i * 78;

  function packScene(t) {
    const o = vis(t, 15.6, 28.6, 0.45);
    if (o <= 0) return '';
    let s = caption(t, 15.8, 28.4, 'pack: push, sync, then delete');
    s += txt(FX, 305, 'folder', { size: 34, weight: 600, o: 0.85 });
    s += txt(SX, 305, 'archive', { size: 34, weight: 600, o: 0.85 });
    s += `<circle cx="${ST[0]}" cy="${ST[1]}" r="100" fill="none" stroke="#fff" stroke-opacity="0.5" stroke-width="4" stroke-dasharray="12 12"/>`;
    s += txt(ST[0], 715, 'compress, then check', { size: 30, weight: 600, o: 0.9 });
    for (let i = 0; i < 2; i++) s += frame(SX - SW / 2, slotY(i), SW, SH, '', { fill: 'rgba(255,255,255,0.6)' });
    const cycles = [16.4, 20.5];
    cycles.forEach((t0, c) => {
      const k1 = ease(seg(t, t0, t0 + 0.7));
      for (let i = c * 3; i < c * 3 + 3; i++) {
        if (k1 > 0 && k1 < 1)
          s += chip(lerp(FX, ST[0], k1), lerp(chipY(i), ST[1], k1), NAMES[i], { s: lerp(1, 0.4, k1), o: 1 - seg(t, t0 + 0.5, t0 + 0.7) });
      }
      const born = seg(t, t0 + 0.5, t0 + 0.8);
      const size = lerp(140, 92, ease(seg(t, t0 + 0.8, t0 + 1.5)));
      const k3 = ease(seg(t, t0 + 1.8, t0 + 2.6));
      const sy = slotY(2 + c);
      if (born > 0 && k3 < 1) {
        const bx = lerp(ST[0], SX, k3), by = lerp(ST[1], sy + SH / 2, k3);
        const bw = lerp(size, SW, k3), bh = lerp(size, SH, k3);
        s += box(bx - bw / 2, by - bh / 2, bw, bh, { r: 18, o: born });
        s += check(ST[0] + 78, ST[1] - 78, { s: pop(seg(t, t0 + 1.3, t0 + 1.7)), o: 1 - seg(t, t0 + 1.8, t0 + 2.1) });
      }
      if (k3 >= 1) s += frame(SX - SW / 2, sy, SW, SH, '');
      const fk = seg(t, t0 + 2.6, t0 + 3.3);
      s += halo(SX - SW / 2, sy, SW, SH, fk, 18);
      s += txt(SX - SW / 2 - 30, sy + SH / 2 + 12, 'fsync', { size: 34, font: MONO, weight: 600, anchor: 'end', o: vis(t, t0 + 2.6, t0 + 3.6, 0.2) });
    });
    NAMES.forEach((n, i) => {
      const t0 = cycles[i < 3 ? 0 : 1];
      const fk = seg(t, t0 + 3.4, t0 + 3.9);
      s += chip(FX, chipY(i), n, { s: 1 - 0.3 * fk, o: 1 - fk });
    });
    s += note(t, 24.3, 28.4, 'durable before delete', { y: 950, size: 52 });
    return grp(s, { o });
  }

  // Big files: packed tail first by truncating, rebuilt head first by appending.
  function bigScene(t) {
    const o = vis(t, 28.6, 41.2, 0.45);
    if (o <= 0) return '';
    let s = caption(t, 28.8, 41.0, 'big files go from the end');
    const X = 260, FY = 340, AY = 620, PW = 350, H = 96;
    s += txt(X, FY - 26, 'video.mov', { size: 34, font: MONO, weight: 600, anchor: 'start', o: 0.9 });
    s += txt(X, AY - 26, 'archive', { size: 34, weight: 600, anchor: 'start', o: 0.9 });
    const packT = i => 29.6 + i * 1.3;     // part 4-i leaves the file
    const unT = j => 35.4 + j * 1.15;      // part j+1 comes back
    // the file: whole, then cut from the end, then grown again from the start
    let len = 4;
    for (let i = 0; i < 4; i++) len -= ease(seg(t, packT(i) + 0.95, packT(i) + 1.2));
    for (let j = 0; j < 4; j++) len += seg(t, unT(j) + 0.8, unT(j) + 0.81);
    s += box(X, FY, 1400, H, { r: 30, fill: 'none', stroke: C.white, sw: 4, o: 0.5, extra: 'stroke-dasharray="14 12"' });
    for (let p = 0; p < Math.ceil(len - 1e-6); p++) {
      const w = Math.min(1, len - p) * PW;
      s += frame(X + p * PW + 4, FY, w - 8, H, w > 0.75 * PW ? 'part ' + (p + 1) : '', { size: 34 });
    }
    // parts in the archive, in the order pushed: part 4 first
    for (let i = 0; i < 4; i++) {
      const part = 4 - i, a = packT(i), k = ease(seg(t, a, a + 0.9));
      const j = part - 1;                     // unpack pops part 1 first (it was pushed last)
      const u = ease(seg(t, unT(j), unT(j) + 0.8));
      if (k <= 0) continue;
      const fx = X + (part - 1) * PW + 4, ax = X + i * PW + 4;
      let x = lerp(fx, ax, k), y = lerp(FY, AY, k);
      if (u > 0) { x = lerp(ax, X + (part - 1) * PW + 4, u); y = lerp(AY, FY, u); }
      if (u < 1) s += frame(x, y, PW - 8, H, 'part ' + part, { size: 34, fill: u > 0 ? C.white : 'rgba(255,255,255,0.85)' });
    }
    s += note(t, 29.8, 35.1, 'pack copies the last part, syncs, then truncates', { y: 900 });
    s += note(t, 35.3, 41.0, 'unpack pops the first part back and appends', { y: 900 });
    s += txt(960, 970, 'only append and truncate: no holes, no rewrites', { size: 34, weight: 600, o: 0.85 * vis(t, 31.5, 41.0, 0.45) });
    return grp(s, { o });
  }

  // Unpack: the top frame is written out, synced, then cut off the archive.
  function unpackScene(t) {
    const o = vis(t, 41.2, 52.4, 0.45);
    if (o <= 0) return '';
    let s = caption(t, 41.4, 52.2, 'unpack: write, sync, then cut');
    const AX = 620, W = 340, H = 70, fy = i => 840 - H - i * 84;
    const FILES = [['x.jpg', 'y.jpg'], ['p.txt', 'q.txt'], ['m.c', 'n.c']];
    const slot = n => [1230 + (n % 2) * 240, 420 + Math.floor(n / 2) * 100];
    s += txt(AX, 305, 'archive', { size: 34, weight: 600, o: 0.85 });
    s += txt(1350, 305, 'folder', { size: 34, weight: 600, o: 0.85 });
    for (let i = 0; i < 5; i++) {
      const c = 4 - i, t0 = 42.2 + c * 3.0;     // frame 5 goes first
      let cut = 0, lift = 0;
      if (c < 3) { lift = out(seg(t, t0, t0 + 0.4)); cut = ease(seg(t, t0 + 2.0, t0 + 2.5)); }
      const h = H * (1 - cut);
      s += frame(AX - W / 2, fy(i) - 26 * lift + (H - h), W, h, cut < 0.4 ? 'frame ' + (i + 1) : '', { size: 30 });
      if (c < 3) {
        const k = ease(seg(t, t0 + 0.4, t0 + 1.2));
        if (k > 0 && k < 1) s += box(lerp(AX, 1350, k) - 50, lerp(fy(i), 520, k), 100, 70 * (1 - 0.3 * k), { r: 16, o: 0.9 });
        FILES[c].forEach((name, n) => {
          const [cx, cy] = slot(c * 2 + n);
          s += chip(cx, cy, name, { s: lerp(0.6, 1, out(seg(t, t0 + 1.1, t0 + 1.4))), o: seg(t, t0 + 1.1, t0 + 1.3) });
        });
        const fk = seg(t, t0 + 1.4, t0 + 2.0);
        const [x0, y0] = slot(c * 2);
        s += halo(x0 - 105, y0 - 32, 450, 64, fk, 20);
        s += txt(AX + W / 2 + 30, fy(i) + H / 2 + 12, 'cut', { size: 32, font: MONO, weight: 600, anchor: 'start', o: vis(t, t0 + 1.95, t0 + 2.7, 0.2) });
      }
    }
    s += note(t, 48.6, 52.2, 'the archive only ever shrinks at its end', { y: 960 });
    return grp(s, { o });
  }

  // kill -9: a torn last frame is trimmed, the block is pushed again.
  function crashScene(t) {
    const o = vis(t, 52.4, 63.4, 0.45);
    if (o <= 0) return '';
    let s = caption(t, 52.6, 63.2, 'kill -9 at any moment');
    const AX = 760, W = 340, H = 70, fy = i => 840 - H - i * 84;
    s += txt(AX, 305, 'archive', { size: 34, weight: 600, o: 0.85 });
    s += txt(1350, 305, 'folder', { size: 34, weight: 600, o: 0.85 });
    for (let i = 0; i < 3; i++) s += frame(AX - W / 2, fy(i), W, H, 'frame ' + (i + 1), { size: 30, fill: 'rgba(255,255,255,0.85)' });
    // first attempt, torn by the kill
    const grow = 0.6 * seg(t, 53.0, 53.9);
    const trim = ease(seg(t, 56.2, 56.9));
    const torn = grow * (1 - trim);
    if (torn > 0.01) {
      s += box(AX - W / 2, fy(3), W * torn, H, { r: 18, fill: t > 53.9 ? C.coral : C.white, extra: 'stroke="#fff" stroke-width="4" stroke-dasharray="10 8"' });
      s += txt(AX - W / 2 + W * 0.6 + 24, fy(3) + H / 2 + 11, 'no trailer', { size: 30, font: MONO, weight: 600, anchor: 'start', o: seg(t, 54.3, 54.7) * (1 - seg(t, 56.0, 56.3)) });
    }
    s += txt(AX - W / 2 + W * 0.6 + 24, fy(3) + H / 2 + 11, 'trimmed', { size: 30, font: MONO, weight: 600, anchor: 'start', o: vis(t, 56.4, 57.4, 0.2) });
    // second attempt, whole
    const again = ease(seg(t, 57.5, 58.6));
    if (again > 0) s += box(AX - W / 2, fy(3), W * again, H, { r: 18 });
    if (again >= 1) s += txt(AX, fy(3) + H / 2 + 11, 'frame 4', { size: 30, fill: C.deep, font: MONO, weight: 600 });
    const fk = seg(t, 58.6, 59.3);
    s += halo(AX - W / 2, fy(3), W, H, fk, 18);
    // the files stay in the folder until the block is safe
    ['a.txt', 'b.txt', 'c.txt'].forEach((n, i) => {
      const gone = seg(t, 59.4 + i * 0.1, 59.9 + i * 0.1);
      s += chip(1350, 460 + i * 100, n, { o: 1 - gone, s: 1 - 0.3 * gone });
    });
    s += txt(1350, 790, 'still here', { size: 34, weight: 600, o: 0.85 * vis(t, 54.4, 59.4, 0.3) });
    // the kill and the rerun
    const flash = 1 - seg(t, 53.9, 54.4);
    if (t > 53.9) s += box(0, 0, 1920, 1080, { fill: '#fff', o: 0.45 * flash });
    s += bolt(1050, 640, { s: pop(seg(t, 53.9, 54.3)) * 1.1, o: 1 - seg(t, 55.3, 55.6) });
    s += txt(1050, 760, 'kill -9', { size: 40, font: MONO, weight: 600, o: seg(t, 54.1, 54.4) * (1 - seg(t, 55.3, 55.6)) });
    s += play(1050, 640, { s: pop(seg(t, 55.5, 55.9)) * 0.9, o: 1 - seg(t, 57.2, 57.5) });
    s += txt(1050, 760, 'run again', { size: 40, weight: 700, o: seg(t, 55.6, 55.9) * (1 - seg(t, 57.2, 57.5)) });
    s += note(t, 59.6, 63.2, 'no journal: every block can be applied twice', { y: 960 });
    return grp(s, { o });
  }

  // Disk use over a pack: a sawtooth that never rises more than one block.
  function blockScene(t) {
    const o = vis(t, 63.4, 71.4, 0.45);
    if (o <= 0) return '';
    let s = caption(t, 63.6, 71.2, 'extra disk: at most one block');
    const X0 = 360, X1 = 1560, Y = v => 800 - (v - 0.3) * 590;
    const N = 10, r = 0.1, c = 0.044;
    s += `<path d="M${X0} 320V800H${X1}" stroke="#fff" stroke-opacity="0.6" stroke-width="4" fill="none"/>`;
    s += txt(X0 + 16, 345, 'disk used', { size: 30, weight: 600, anchor: 'start', o: 0.85 });
    s += txt(X1, 850, 'time', { size: 30, weight: 600, anchor: 'end', o: 0.85 });
    const pts = [];
    let u = 1.0;
    const dx = (X1 - X0) / N;
    for (let k = 0; k < N; k++) {
      const x = X0 + k * dx;
      pts.push([x, u], [x + 0.55 * dx, u + c], [x + 0.85 * dx, u + c], [x + 0.85 * dx, u + c - r], [x + dx, u + c - r]);
      u += c - r;
    }
    const prog = X0 + (X1 - X0) * seg(t, 64.2, 68.8);
    let d = '';
    for (let i = 0; i < pts.length; i++) {
      const [x, v] = pts[i];
      if (x > prog) {
        const [px, pv] = pts[i - 1];
        if (x > px) d += `L${n1(prog)} ${n1(Y(lerp(pv, v, (prog - px) / (x - px))))}`;
        break;
      }
      d += `${i ? 'L' : 'M'}${n1(x)} ${n1(Y(v))}`;
    }
    if (d) s += `<path d="${d}" stroke="#fff" stroke-width="8" stroke-linejoin="round" stroke-linecap="round" fill="none"/>`;
    const lo = seg(t, 64.6, 65.1);
    s += `<path d="M${X0} ${n1(Y(1))}H${X1}" stroke="#fff" stroke-opacity="${(0.55 * lo).toFixed(3)}" stroke-width="3" stroke-dasharray="6 10"/>`;
    s += `<path d="M${X0} ${n1(Y(1 + c))}H${X1}" stroke="#fff" stroke-opacity="${lo.toFixed(3)}" stroke-width="4" stroke-dasharray="16 12"/>`;
    s += txt(X1, Y(1 + c) - 18, 'start + one block', { size: 32, weight: 600, anchor: 'end', o: lo });
    s += txt(X1, Y(0.44) + 70, 'folder gone, archive left', { size: 30, weight: 600, anchor: 'end', o: 0.9 * seg(t, 68.8, 69.3) });
    s += note(t, 66.8, 71.2, 'push, then free: a block exists twice for a moment, never more', { y: 960, size: 38 });
    return grp(s, { o });
  }

  // Threads: many cores compress, one thread pushes in order.
  const DUR = [1.3, 0.8, 1.7, 1.0, 0.9, 1.5, 0.7, 1.2];
  function blocks() {
    let pushed = 0;
    return DUR.map((d, b) => {
      const start = 72.4 + Math.floor(b / 4) * 1.9 + (b % 4) * 0.15, done = start + d;
      pushed = Math.max(done, pushed + 0.35);
      return { start, done, pushed };
    });
  }

  function threadScene(t) {
    const o = vis(t, 71.4, 80.2, 0.45);
    if (o <= 0) return '';
    let s = caption(t, 71.6, 80.0, 'many cores, the same bytes');
    const L0 = 520, L1 = 1180, laneY = i => 360 + i * 95, OY = 820;
    for (let i = 0; i < 4; i++) {
      s += txt(L0 - 40, laneY(i) + 12, 'core ' + (i + 1), { size: 30, weight: 600, anchor: 'end', o: 0.85 });
      s += box(L0, laneY(i) - 30, L1 - L0, 60, { r: 30, o: 0.18 });
    }
    s += txt(L0 - 40, OY + 46, 'archive', { size: 30, weight: 600, anchor: 'end', o: 0.85 });
    s += box(L0, OY, 1100, 70, { r: 23, fill: 'none', stroke: C.white, sw: 4, o: 0.6 });
    blocks().forEach(({ start, done, pushed }, b) => {
      const lane = b % 4;
      const pk = ease(seg(t, pushed, pushed + 0.45));
      if (t < start) return;
      const k = seg(t, start, done);
      const lx = lerp(L0 + 40, L1 - 40, k), ly = laneY(lane);
      const ox = L0 + 40 + b * 135, oy = OY + 35;
      const x = lerp(lx, ox, pk), y = lerp(ly, oy, pk);
      const fill = k < 1 ? 'rgba(255,255,255,0.75)' : C.white;
      s += frame(x - 55, y - 26, 110, 52, String(b + 1), { size: 30, fill });
    });
    s += note(t, 76.6, 80.0, 'compressed in parallel, pushed in order', { y: 970, size: 40 });
    return grp(s, { o });
  }

  function outro(t) {
    const o = seg(t, 80.0, 80.6);
    if (o <= 0) return '';
    return grp(
      hourglass({ x: 960, y: 340, s: 1.05 * pop(seg(t, 80.0, 80.8)), top: 0.5, bot: 0.4, flow: t }) +
      txt(960, 620, 'sandglass', { size: 104, o: seg(t, 80.4, 81.0) }) +
      txt(960, 700, 'zstd · LZMA2 · zlib · bzip2 · store, levels 1 to 9', { size: 38, weight: 600, o: 0.92 * seg(t, 81.0, 81.5) }) +
      txt(960, 760, 'written in C, one static binary for macOS, Linux and Windows', { size: 38, weight: 600, o: 0.92 * seg(t, 81.3, 81.8) }) +
      txt(960, 870, 'docs/how-it-works.md', { size: 36, font: MONO, weight: 500, o: 0.85 * seg(t, 81.8, 82.3) }),
      { o });
  }

  PARTS['2'] = {
    name: 'how-it-works',
    duration: 86,
    poster: 0,
    // [time, sound, options]: see sound.mjs
    sounds: () => {
      const s = [[0.1, 'chime'], [0.3, 'sand', { dur: 3.8, gain: 0.7 }], [5.0, 'tock', { pitch: 0.9 }]];
      for (let i = 0; i < 4; i++) s.push([5.5 + i * 0.55, 'tock', { pitch: 1 + i * 0.06 }]);
      s.push([8.3, 'whoosh', { dur: 0.9 }]);
      for (let i = 0; i < 4; i++) s.push([9.0 + i * 0.35, 'pop', { pitch: 1 + i * 0.08, pan: -0.4 + i * 0.27 }]);
      for (const t0 of [16.4, 20.5])
        s.push([t0, 'whoosh', { dur: 0.7, pan: -0.3 }], [t0 + 0.5, 'pop'], [t0 + 0.8, 'blip'], [t0 + 1.3, 'tick'],
          [t0 + 1.8, 'whoosh', { dur: 0.8, pan: 0.3 }], [t0 + 2.6, 'tock', { pan: 0.4 }], [t0 + 2.65, 'ding', { pan: 0.4 }],
          [t0 + 3.4, 'free', { pan: -0.4 }]);
      for (let i = 0; i < 4; i++) {
        const a = 29.6 + i * 1.3;
        s.push([a, 'whoosh', { dur: 0.9, gain: 0.7 }], [a + 0.9, 'tock'], [a + 0.98, 'snip', { pan: 0.3 }]);
      }
      for (let j = 0; j < 4; j++) { const a = 35.4 + j * 1.15; s.push([a, 'whoosh', { dur: 0.8, gain: 0.7 }], [a + 0.8, 'tock', { pitch: 1.1 }]); }
      for (let c = 0; c < 3; c++) {
        const t0 = 42.2 + c * 3;
        s.push([t0, 'pop', { pan: -0.4 }], [t0 + 0.4, 'whoosh', { dur: 0.8 }], [t0 + 1.1, 'pop', { pitch: 1.2, pan: 0.4 }],
          [t0 + 1.4, 'ding', { pan: 0.4 }], [t0 + 2.0, 'snip', { pan: -0.4 }]);
      }
      s.push([53.0, 'sand', { dur: 0.9, gain: 0.6 }], [53.9, 'zap'], [55.5, 'pop'], [56.2, 'snip'],
        [57.5, 'whoosh', { dur: 1.1 }], [58.6, 'tock'], [58.65, 'ding'],
        [59.4, 'free', { pan: 0.4 }], [59.5, 'free', { pitch: 0.9, pan: 0.4 }], [59.6, 'free', { pitch: 0.8, pan: 0.4 }]);
      for (let k = 0; k < 10; k++) s.push([64.2 + 4.6 * (k + 0.85) / 10, 'tick', { gain: 0.7, pitch: 1 - k * 0.03 }]);
      s.push([64.6, 'pop']);
      blocks().forEach(({ start, pushed }, b) => s.push([start, 'tick', { gain: 0.35, pitch: 1.3 }], [pushed + 0.45, 'tock', { pitch: 1 + b * 0.04 }]));
      s.push([80.0, 'chime'], [80.4, 'sand', { dur: 5.4, gain: 0.6 }]);
      return s;
    },
    frame: t => title(t) + format(t) + packScene(t) + bigScene(t) + unpackScene(t) + crashScene(t) + blockScene(t) + threadScene(t) + outro(t),
  };
})();
