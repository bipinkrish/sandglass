'use strict';
// Video 1: what sandglass does, for everyone. About a minute.

(function () {
  const HG = { x: 680, y: 545, s: 1.75 };   // the big sandglass of the middle scene

  // Starts complete, so the first frame doubles as the video's preview.
  function intro(t) {
    const f = seg(t, 0, 5.2);
    return grp(
      hourglass({ x: 960, y: 420, s: 1.55, top: 0.7 - 0.25 * f, bot: 0.25 + 0.25 * f, flow: t * 1.1 }) +
      txt(960, 800, 'sandglass', { size: 120 }) +
      txt(960, 880, 'archive a folder in place', { size: 46, weight: 600, o: 0.9 }),
      { o: 1 - seg(t, 4.7, 5.2) });
  }

  // The problem: a full disk, and zip needing room for a copy.
  function problem(t) {
    const o = vis(t, 5, 14.4, 0.5);
    if (o <= 0) return '';
    const X = 460, Y = 480, Wd = 1000, Hh = 110, FULL = 0.982;
    let s = caption(t, 5.3, 8.9, '5 GB folder, 40 MB free');
    s += caption(t, 9.0, 14.2, 'zip needs room for a copy');
    const g = ease(seg(t, 5.4, 6.6));
    const z = ease(seg(t, 9.6, 12.2));               // the zip archive growing
    const full = seg(t, 9.8, 10.1);
    s += disk(X, Y, Wd, Hh, [{ v: FULL * g, fill: C.white }, { v: (1 - FULL) * full, fill: C.white, o: 0.6 }],
      { outline: z > 0.05 ? C.coral : C.white });
    s += folder(X + 70, Y + Hh / 2, { s: 0.45, fill: C.lo, o: seg(t, 6.2, 6.7) });
    s += txt(X + 120, Y + Hh / 2 + 15, 'data   5 GB', { size: 42, fill: C.deep, anchor: 'start', o: seg(t, 6.2, 6.7) });
    const fo = seg(t, 6.8, 7.3) * (1 - full);
    s += `<path d="M${X + Wd - 10} ${Y - 8}V${Y - 40}" stroke="#fff" stroke-width="4" opacity="${fo.toFixed(3)}"/>`;
    s += txt(X + Wd + 4, Y - 56, '40 MB free', { size: 36, weight: 600, anchor: 'end', o: fo });
    if (z > 0) {
      const L = 360 * z;
      s += box(X + Wd - 8, Y, 8 + L, Hh, { r: Hh / 3, fill: C.coral });
      s += txt(X + Wd + L / 2, Y + Hh / 2 + 14, 'data.zip', { size: 38, o: seg(t, 10.8, 11.3) });
    }
    const bad = pop(seg(t, 12.2, 12.7));
    s += cross(880, 720, { s: bad * 1.2 });
    s += txt(930, 736, 'disk full', { size: 52, anchor: 'start', o: seg(t, 12.3, 12.7) });
    return grp(s, { o });
  }

  // sandglass moving the folder into the archive, an interruption, then the flip.
  const P = t => (t < 21 ? 0.45 * seg(t, 15.2, 21) : 0.45 + 0.55 * seg(t, 26, 32));
  const Q = t => seg(t, 35.8, 41);
  const running = t => (t > 15.2 && t < 21) || (t > 26 && t < 32) || (t > 35.8 && t < 41);

  function inplace(t) {
    const o = vis(t, 14.2, 42.2, 0.5);
    if (o <= 0) return '';
    let s = caption(t, 14.6, 33.7, 'sandglass moves it, a block at a time');
    s += caption(t, 33.9, 41.9, 'unpack: turn it over');
    const p = P(t), q = Q(t), flow = running(t) ? t * 1.3 : null;
    const spin = ease(seg(t, 34.0, 35.3));
    const settle = seg(t, 35.3, 35.7);
    let folderGB, sandGB, names;
    if (t < 34) {
      s += hourglass({ ...HG, top: 0.85 * (1 - p), bot: 0.85 * p, flow });
      folderGB = 5 * (1 - p); sandGB = 2.2 * p; names = ['data', 'data.sand'];
    } else {
      s += hourglass({ ...HG, r: -8 + 180 * spin, top: 0, bot: 0.85, o: 1 - settle });
      s += hourglass({ ...HG, top: 0.85 * (1 - q), bot: 0.85 * q, flow, o: settle });
      folderGB = 5 * q; sandGB = 2.2 * (1 - q); names = ['data.sand', 'data'];
    }
    const lo = Math.min(1 - seg(t, 33.8, 34.1), 1) + seg(t, 35.4, 35.8);
    const sizes = t < 34 ? [folderGB, sandGB] : [sandGB, folderGB];
    [[455, 0], [700, 1]].forEach(([y, i]) => {
      s += txt(940, y, names[i], { size: 56, anchor: 'start', font: MONO, weight: 600, o: lo });
      s += txt(940, y + 56, sizes[i].toFixed(1) + ' GB', { size: 42, weight: 600, anchor: 'start', o: 0.85 * lo });
    });
    // the disk under it all: archive, folder, free
    const D = 5.6;
    s += disk(460, 860, 1000, 64, [{ v: sandGB / D, fill: C.deep }, { v: folderGB / D, fill: C.white }], { o: seg(t, 15, 15.5) });
    s += txt(960, 990, 'needs only 8 MB free', { size: 40, weight: 600, o: 0.92 * vis(t, 16.2, 41.9, 0.45) });

    // the interruption
    const io = vis(t, 21, 25.8, 0.35);
    if (io > 0) {
      s += box(0, 0, 1920, 1080, { fill: C.ink, o: 0.78 * io });
      s += power(960, 470, { s: pop(seg(t, 21.1, 21.6)), o: 1 - seg(t, 23.2, 23.5) });
      s += txt(960, 640, 'power cut', { size: 64, o: seg(t, 21.4, 21.8) * (1 - seg(t, 23.2, 23.5)) });
      s += play(970, 470, { s: pop(seg(t, 23.4, 23.9)) });
      s += txt(960, 640, 'run it again', { size: 64, o: seg(t, 23.6, 24) });
    }
    return grp(s, { o });
  }

  // --keep or --delete
  function modes(t) {
    const o = vis(t, 42, 49.4, 0.45);
    if (o <= 0) return '';
    let s = caption(t, 42.3, 49.2, 'you choose');
    [[640, '--keep', 'like zip: keeps both', 0], [1280, '--delete', 'in place: needs no room', 1]].forEach(([x, name, sub, i]) => {
      const k = out(seg(t, 42.6 + i * 0.3, 43.3 + i * 0.3));
      let c = box(-280, -210, 560, 420, { r: 48, fill: '#fff', o: 0.2 }) +
        txt(0, -110, name, { size: 64, font: MONO, weight: 600 }) +
        txt(0, 160, sub, { size: 38, weight: 600, o: 0.92 });
      if (i === 0) c += folder(-80, 20, { s: 0.85 }) + txt(0, 36, '+', { size: 64 }) + sandfile(85, 20, { s: 0.85 });
      else c += folder(-100, 20, { s: 0.85, o: 0.35 }) + arrow(-30, 20, 30, 20) + sandfile(105, 20, { s: 0.85 });
      s += grp(c, { x, y: 600 + 50 * (1 - k), o: k });
    });
    return grp(s, { o });
  }

  function outro(t) {
    const o = seg(t, 49.2, 49.8);
    if (o <= 0) return '';
    return grp(
      hourglass({ x: 960, y: 380, s: 1.25 * pop(seg(t, 49.2, 50)), top: 0.5, bot: 0.4, flow: t }) +
      txt(960, 700, 'sandglass', { size: 110, o: seg(t, 49.6, 50.2) }) +
      txt(960, 785, 'one small program  ·  macOS  ·  Linux  ·  Windows', { size: 40, weight: 600, o: 0.92 * seg(t, 50.2, 50.8) }) +
      txt(960, 900, 'sandglass pack data --delete', { size: 38, font: MONO, weight: 500, o: 0.85 * seg(t, 50.8, 51.4) }),
      { o });
  }

  PARTS['1'] = {
    name: 'what-it-does',
    duration: 55,
    poster: 0,
    // [time, sound, options]: see sound.mjs
    sounds: () => [
      [0.1, 'chime'], [0.3, 'sand', { dur: 4.6 }],
      [5.4, 'whoosh', { dur: 1.1 }], [6.2, 'pop'], [6.8, 'tick'],
      [9.6, 'whoosh', { dur: 2.6 }], [12.2, 'low'],
      [15.2, 'sand', { dur: 5.8 }], [21.0, 'powerdown'], [23.4, 'pop'], [23.5, 'ding'],
      [26.0, 'sand', { dur: 6.0 }], [32.0, 'chime', { gain: 0.7 }],
      [34.0, 'whoosh', { dur: 1.4 }], [35.8, 'sand', { dur: 5.2 }], [41.0, 'ding'],
      [42.6, 'pop', { pan: -0.3 }], [42.9, 'pop', { pitch: 1.2, pan: 0.3 }],
      [49.2, 'chime'], [49.6, 'sand', { dur: 5.2, gain: 0.6 }],
    ],
    frame: t => intro(t) + problem(t) + inplace(t) + modes(t) + outro(t),
  };
})();
