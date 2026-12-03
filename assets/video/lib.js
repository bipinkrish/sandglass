'use strict';
// Drawing helpers shared by the two explainer videos. A frame is a pure
// function of time: PARTS[n].frame(t) returns the SVG of second t, 1920x1080.

const PARTS = {};
const C = {
  hi: '#c9b8ff', lo: '#a58bf8',   // the logo's two lavenders
  white: '#fff',
  ink: '#2b1f66',                 // dark violet, for text on white
  deep: '#6a4fe0',                // a second fill, darker than the background
  coral: '#ff6f8e',               // the one warning colour
};
const FONT = "'SF Pro Rounded', ui-rounded, system-ui, -apple-system, 'Segoe UI', sans-serif";
const MONO = "'SF Mono', ui-monospace, Menlo, Consolas, monospace";

const clamp = (x, a = 0, b = 1) => Math.min(b, Math.max(a, x));
const lerp = (a, b, k) => a + (b - a) * k;
const seg = (t, a, b) => clamp((t - a) / (b - a));                 // 0 before a, 1 after b
const ease = k => (k < 0.5 ? 4 * k * k * k : 1 - Math.pow(-2 * k + 2, 3) / 2);
const out = k => 1 - Math.pow(1 - k, 3);
const pop = k => 1 + 2.6 * Math.pow(k - 1, 3) + 1.6 * Math.pow(k - 1, 2);  // overshoots a little
const vis = (t, a, b, f = 0.4) => Math.min(seg(t, a, a + f), 1 - seg(t, b - f, b));  // shown from a to b
const esc = s => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
const n1 = x => x.toFixed(1);

let ids = 0;   // clip-path ids, reset every frame

function grp(inner, { x = 0, y = 0, s = 1, r = 0, o = 1 } = {}) {
  if (o <= 0.001 || s <= 0.001 || !inner) return '';
  return `<g transform="translate(${n1(x)} ${n1(y)}) rotate(${n1(r)}) scale(${s.toFixed(3)})" opacity="${o.toFixed(3)}">${inner}</g>`;
}
function txt(x, y, s, { size = 56, fill = C.white, weight = 700, anchor = 'middle', font = FONT, o = 1 } = {}) {
  if (o <= 0.001) return '';
  return `<text x="${n1(x)}" y="${n1(y)}" font-family="${font}" font-size="${size}" font-weight="${weight}" fill="${fill}" text-anchor="${anchor}" opacity="${o.toFixed(3)}">${esc(s)}</text>`;
}
function box(x, y, w, h, { r = 0, fill = C.white, o = 1, stroke = 'none', sw = 0, extra = '' } = {}) {
  if (o <= 0.001 || w <= 0.5 || h <= 0.5) return '';
  return `<rect x="${n1(x)}" y="${n1(y)}" width="${n1(w)}" height="${n1(h)}" rx="${n1(Math.min(r, w / 2, h / 2))}" fill="${fill}" opacity="${o.toFixed(3)}" stroke="${stroke}" stroke-width="${sw}" ${extra}/>`;
}
// an outline that grows and fades around a box: "this is now on disk"
function halo(x, y, w, h, k, r = 20) {
  if (k <= 0 || k >= 1) return '';
  const e = 8 + 36 * out(k);
  return box(x - e, y - e, w + 2 * e, h + 2 * e, { r: r + e, fill: 'none', stroke: C.white, sw: 5, o: 1 - k });
}

function caption(t, a, b, s, { y = 190, size = 64 } = {}) {
  const o = vis(t, a, b, 0.45);
  return txt(960, y + 24 * (1 - out(seg(t, a, a + 0.6))), s, { size, o });
}
function note(t, a, b, s, { y = 960, size = 42 } = {}) {
  return txt(960, y, s, { size, weight: 600, o: 0.92 * vis(t, a, b, 0.45) });
}

// The logo, drawn in its own 256 box. top and bot: how full each bulb is, 0-1.
// flow: a running clock for the falling blocks, or null when nothing falls.
function rpoly(pts, cuts) {
  let d = '';
  for (let i = 0; i < pts.length; i++) {
    const p = pts[(i + pts.length - 1) % pts.length], v = pts[i], q = pts[(i + 1) % pts.length], c = cuts[i];
    const u = (a, b) => { const dx = b[0] - a[0], dy = b[1] - a[1], l = Math.hypot(dx, dy); return [dx / l, dy / l]; };
    const a = u(v, p), b = u(v, q);
    d += `${i ? 'L' : 'M'}${n1(v[0] + a[0] * c)} ${n1(v[1] + a[1] * c)}Q${v[0]} ${v[1]} ${n1(v[0] + b[0] * c)} ${n1(v[1] + b[1] * c)}`;
  }
  return d + 'Z';
}
const TOP = rpoly([[76, 70], [180, 70], [128, 128]], [16, 16, 6]);
const BOT = rpoly([[76, 186], [180, 186], [128, 128]], [16, 16, 6]);

function hourglass({ x, y, s = 1, r = -8, top = 0, bot = 0, flow = null, o = 1, glass = 0.4 }) {
  const id = 'c' + ids++;
  const lvl = 128 - 58 * Math.sqrt(clamp(top));
  const apex = 190 - 62 * Math.sqrt(clamp(bot));
  let h = `<defs><clipPath id="${id}t"><path d="${TOP}"/></clipPath><clipPath id="${id}b"><path d="${BOT}"/></clipPath></defs>`;
  h += `<path d="${TOP}" fill="#fff" fill-opacity="${glass}"/><path d="${BOT}" fill="#fff" fill-opacity="${glass}"/>`;
  if (top > 0.002) h += `<rect clip-path="url(#${id}t)" x="60" y="${n1(lvl)}" width="136" height="${n1(140 - lvl)}" fill="#fff"/>`;
  if (bot > 0.002) h += `<path clip-path="url(#${id}b)" d="M40 200L128 ${n1(apex)}L216 200Z" fill="#fff"/>`;
  if (flow !== null && top > 0.002) {
    const len = Math.min(apex, 184) - 128;
    for (let k = 0; k < 3; k++) {
      const ph = (flow + k / 3) % 1, sz = 4 + 4 * ph;
      h += `<rect x="${n1(128 - sz / 2)}" y="${n1(126 + ph * len - sz / 2)}" width="${n1(sz)}" height="${n1(sz)}" rx="1.5" fill="#fff"/>`;
    }
  }
  h += '<rect x="64" y="40" width="128" height="24" rx="12" fill="#fff"/><rect x="64" y="192" width="128" height="24" rx="12" fill="#fff"/>';
  return grp(`<g transform="translate(-128 -128)">${h}</g>`, { x, y, s, r, o });
}

// Icons, centred on (x, y), about 100 px across at s = 1.
function folder(x, y, { s = 1, o = 1, fill = C.white } = {}) {
  return grp(`<path d="M-60 -36Q-60 -48 -48 -48H-20L-8 -36H48Q60 -36 60 -24V36Q60 48 48 48H-48Q-60 48 -60 36Z" fill="${fill}"/>`, { x, y, s, o });
}
function sandfile(x, y, { s = 1, o = 1 } = {}) {
  return grp(`<path d="M-40 -56H14L44 -26V44Q44 56 32 56H-40Q-52 56 -52 44V-44Q-52 -56 -40 -56Z" fill="#fff"/>
    <path d="M14 -56V-34Q14 -26 22 -26H44Z" fill="${C.hi}"/>
    <path d="M-27 -26H13L-7 2ZM-27 30H13L-7 2Z" fill="${C.lo}"/>
    <rect x="-30" y="-34" width="46" height="8" rx="4" fill="${C.lo}"/><rect x="-30" y="30" width="46" height="8" rx="4" fill="${C.lo}"/>`, { x, y, s, o });
}
function power(x, y, { s = 1, o = 1 } = {}) {
  return grp('<path d="M-30 -34A46 46 0 1 0 30 -34" fill="none" stroke="#fff" stroke-width="14" stroke-linecap="round"/><path d="M0 -58V-6" stroke="#fff" stroke-width="14" stroke-linecap="round"/>', { x, y, s, o });
}
function play(x, y, { s = 1, o = 1 } = {}) {
  return grp('<path d="M-26 -40Q-26 -50 -16 -45L38 -8Q46 0 38 8L-16 45Q-26 50 -26 40Z" fill="#fff"/>', { x, y, s, o });
}
function bolt(x, y, { s = 1, o = 1, fill = C.white } = {}) {
  return grp(`<path d="M10 -60L-34 8H-2L-12 60L34 -8H2Z" fill="${fill}" stroke="${fill}" stroke-width="6" stroke-linejoin="round"/>`, { x, y, s, o });
}
function check(x, y, { s = 1, o = 1, fill = C.deep } = {}) {
  return grp(`<circle r="30" fill="${fill}"/><path d="M-13 1L-4 10L14 -9" fill="none" stroke="#fff" stroke-width="7" stroke-linecap="round" stroke-linejoin="round"/>`, { x, y, s, o });
}
function cross(x, y, { s = 1, o = 1, fill = C.coral } = {}) {
  return grp(`<circle r="30" fill="${fill}"/><path d="M-10 -10L10 10M10 -10L-10 10" stroke="#fff" stroke-width="7" stroke-linecap="round"/>`, { x, y, s, o });
}
function arrow(x1, y1, x2, y2, { o = 1, w = 6 } = {}) {
  if (o <= 0.001) return '';
  const a = Math.atan2(y2 - y1, x2 - x1), h = 18;
  const p = (r, d) => `${n1(x2 - h * Math.cos(a + d))} ${n1(y2 - h * Math.sin(a + d))}`;
  return `<g opacity="${o.toFixed(3)}" stroke="#fff" stroke-width="${w}" stroke-linecap="round" stroke-linejoin="round" fill="none"><path d="M${x1} ${y1}L${x2} ${y2}"/><path d="M${p(0, 0.6)}L${x2} ${y2}L${p(0, -0.6)}"/></g>`;
}

// A disk as a rounded bar. parts: [{v: share of the disk, fill, o}], left to right.
function disk(x, y, w, h, parts, { o = 1, outline = C.white } = {}) {
  const id = 'c' + ids++, r = h / 3;
  let inner = '', cx = x;
  for (const p of parts) { inner += box(cx, y, w * p.v, h, { fill: p.fill, o: p.o ?? 1 }); cx += w * p.v; }
  return grp(`<defs><clipPath id="${id}"><rect x="${x}" y="${y}" width="${w}" height="${h}" rx="${r}"/></clipPath></defs>
    <rect x="${x}" y="${y}" width="${w}" height="${h}" rx="${r}" fill="#fff" fill-opacity="0.16"/>
    <g clip-path="url(#${id})">${inner}</g>
    <rect x="${x}" y="${y}" width="${w}" height="${h}" rx="${r}" fill="none" stroke="${outline}" stroke-width="5"/>`, { o });
}

// A file name on a white chip (centred), and a block or frame of the archive.
function chip(x, y, label, { s = 1, o = 1, w = 210 } = {}) {
  return grp(box(-w / 2, -32, w, 64, { r: 20 }) + txt(0, 11, label, { size: 30, fill: C.deep, font: MONO, weight: 600 }), { x, y, s, o });
}
function frame(x, y, w, h, label, { o = 1, fill = C.white, tc = C.deep, size = 32, extra = '' } = {}) {
  return grp(box(x, y, w, h, { r: Math.min(18, h / 3), fill, extra }) +
    (label && w > 60 ? txt(x + w / 2, y + h / 2 + size * 0.36, label, { size, fill: tc, font: MONO, weight: 600 }) : ''), { o });
}

// Drawn over the poster image only, so the README shows it is a video.
function playBadge() {
  return '<circle cx="1790" cy="950" r="76" fill="#2b1f66" fill-opacity="0.6"/>' + play(1800, 950, { s: 0.85 });
}

function background() {
  return `<defs><linearGradient id="bg" x1="0" y1="0" x2="0.25" y2="1"><stop offset="0" stop-color="${C.hi}"/><stop offset="1" stop-color="${C.lo}"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#bg)"/>`;
}
