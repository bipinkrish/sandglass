// Sound effects for the explainer videos, synthesised: nothing is recorded or
// downloaded. A part lists cues as [time, name, {gain, pitch, dur, pan}];
// renderAudio mixes them, adds a little room reverb and returns a stereo
// 48 kHz 16-bit WAV. Everything is deterministic, so a render is repeatable.

const SR = 48000;
let seed = 1;
const rnd = () => { seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0; return seed / 4294967296; };
const noise = () => rnd() * 2 - 1;
const len = d => Math.max(1, Math.round(d * SR));

// A tone gliding from f0 to f1, decaying with time constant tau.
function tone(dur, f0, f1, tau, { attack = 0.004, partials = [[1, 1]] } = {}) {
  const n = len(dur), out = new Float32Array(n);
  let ph = 0;
  for (let i = 0; i < n; i++) {
    const t = i / SR;
    ph += 2 * Math.PI * f0 * Math.pow(f1 / f0, t / dur) / SR;
    let v = 0;
    for (const [m, a] of partials) v += a * Math.sin(ph * m);
    out[i] = v * Math.min(1, t / attack) * Math.exp(-t / tau);
  }
  return out;
}

// RBJ biquad, applied in place.
function biquad(x, type, f, q = 0.7) {
  const w = 2 * Math.PI * f / SR, c = Math.cos(w), al = Math.sin(w) / (2 * q);
  let b0, b1, b2;
  if (type === 'lp') { b0 = (1 - c) / 2; b1 = 1 - c; b2 = b0; }
  else if (type === 'hp') { b0 = (1 + c) / 2; b1 = -(1 + c); b2 = b0; }
  else { b0 = al; b1 = 0; b2 = -al; }                    // band pass
  const a0 = 1 + al, a1 = -2 * c, a2 = 1 - al;
  let x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  for (let i = 0; i < x.length; i++) {
    const y = (b0 * x[i] + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2) / a0;
    x2 = x1; x1 = x[i]; y2 = y1; y1 = y; x[i] = y;
  }
  return x;
}

function burst(dur, tau, filters) {
  const n = len(dur), out = new Float32Array(n);
  for (let i = 0; i < n; i++) out[i] = noise() * Math.exp(-i / SR / tau);
  for (const [type, f, q] of filters) biquad(out, type, f, q);
  return out;
}

function mixInto(dst, src, at = 0, g = 1) {
  for (let i = 0; i < src.length && at + i < dst.length; i++) dst[at + i] += src[i] * g;
  return dst;
}

const SOUNDS = {
  // something appears: a small bubbly blip
  pop: ({ pitch = 1 }) => tone(0.14, 760 * pitch, 440 * pitch, 0.035, { partials: [[1, 1], [2, 0.15]] }),
  // a block lands: a soft wooden knock
  tock: ({ pitch = 1 }) => mixInto(tone(0.18, 430 * pitch, 390 * pitch, 0.045, { attack: 0.002, partials: [[1, 1], [2.32, 0.35], [4.1, 0.08]] }),
    burst(0.02, 0.003, [['lp', 3500]]), 0, 0.25),
  // a small check or step
  tick: ({ pitch = 1 }) => mixInto(tone(0.05, 2300 * pitch, 2100 * pitch, 0.01, { attack: 0.001 }),
    burst(0.01, 0.0015, [['hp', 2000]]), 0, 0.4),
  // compressing: a quick downward squeeze
  blip: ({ pitch = 1 }) => tone(0.16, 1150 * pitch, 640 * pitch, 0.06, { partials: [[1, 1], [2, 0.1]] }),
  // files removed: a short falling note
  free: ({ pitch = 1 }) => tone(0.18, 560 * pitch, 280 * pitch, 0.06, { partials: [[1, 1], [2, 0.12]] }),
  // made durable: a single soft bell note
  ding: ({ pitch = 1 }) => tone(0.9, 1318 * pitch, 1318 * pitch, 0.22, { attack: 0.003, partials: [[1, 1], [2.76, 0.08], [5.4, 0.02]] }),
  // a scene opening or a job done: two bell notes, a fifth apart
  chime: ({ pitch = 1 }) => {
    const bell = f => tone(2.2, f, f, 0.55, { attack: 0.004, partials: [[1, 1], [2.0, 0.2], [2.76, 0.1], [5.4, 0.03]] });
    return mixInto(mixInto(new Float32Array(len(2.4)), bell(784 * pitch)), bell(1175 * pitch), len(0.09), 0.7);
  },
  // something cut off the end: a dry snip
  snip: () => mixInto(burst(0.06, 0.007, [['hp', 2600], ['lp', 9000]]), tone(0.04, 3100, 2600, 0.006, { attack: 0.001 }), 0, 0.3),
  // moving: filtered noise that swells and fades
  whoosh: ({ dur = 0.8 }) => {
    const n = len(dur), out = new Float32Array(n);
    let y = 0, y2 = 0, z = 0;
    for (let i = 0; i < n; i++) {
      const k = i / n, s = Math.sin(Math.PI * k);
      const a = 1 - Math.exp(-2 * Math.PI * (250 + 1800 * s) / SR);
      y += a * (noise() - y);              // two low passes with a moving cutoff
      y2 += a * (y - y2);
      z += 0.02 * (y2 - z);                // minus a slow low pass: drops the rumble
      out[i] = 1.8 * (y2 - z) * s * s;
    }
    return out;
  },
  // sand running: sparse grains ringing high, over a faint hiss
  sand: ({ dur = 2 }) => {
    const n = len(dur), grains = new Float32Array(n), hiss = new Float32Array(n);
    for (let i = 0; i < n; i++) {
      if (rnd() < 420 / SR) grains[i] = noise() * (0.4 + 0.6 * rnd());
      hiss[i] = noise();
    }
    biquad(grains, 'bp', 5200, 1.2);
    biquad(hiss, 'hp', 3500);
    biquad(hiss, 'lp', 9000);
    const fade = len(0.3);
    for (let i = 0; i < n; i++) grains[i] = (grains[i] * 3 + hiss[i] * 0.05) * Math.min(1, i / fade, (n - i) / fade);
    return grains;
  },
  // a problem: two low notes falling
  low: () => {
    const note = (f0, f1) => tone(0.7, f0, f1, 0.22, { attack: 0.01, partials: [[1, 1], [2, 0.3], [3, 0.08]] });
    return mixInto(mixInto(new Float32Array(len(1.0)), note(200, 185)), note(150, 120), len(0.16));
  },
  // power cut: a falling sweep
  powerdown: () => tone(1.0, 540, 60, 0.4, { attack: 0.01, partials: [[1, 1], [2, 0.2]] }),
  // kill -9: a crackle and a thump
  zap: () => mixInto(burst(0.3, 0.05, [['bp', 1800, 0.8]]), tone(0.45, 120, 50, 0.13, { attack: 0.002 }), 0, 1.6),
};
const GAIN = { pop: 0.16, tock: 0.22, tick: 0.1, blip: 0.08, free: 0.1, ding: 0.06, chime: 0.09, snip: 0.12,
  whoosh: 0.09, sand: 0.09, low: 0.15, powerdown: 0.16, zap: 0.12 };
const MASTER = 2.3;

// A small Schroeder room: four combs into two all-passes, per channel.
function reverb(x, side) {
  const out = new Float32Array(x.length);
  for (const ms of side ? [31.3, 36.7, 40.9, 44.3] : [29.7, 37.1, 41.1, 43.7]) {
    const d = len(ms / 1000), buf = new Float32Array(d);
    let p = 0, damp = 0;
    for (let i = 0; i < x.length; i++) {
      const y = buf[p];
      damp += 0.35 * (y - damp);
      buf[p] = x[i] + 0.8 * damp;
      p = (p + 1) % d;
      out[i] += y * 0.25;
    }
  }
  for (const ms of [5.0, 1.7]) {
    const d = len(ms / 1000), buf = new Float32Array(d);
    let p = 0;
    for (let i = 0; i < out.length; i++) {
      const b = buf[p], y = -0.7 * out[i] + b;
      buf[p] = out[i] + 0.7 * y;
      p = (p + 1) % d;
      out[i] = y;
    }
  }
  return out;
}

export function renderAudio(cues, duration) {
  seed = 1;
  const n = len(duration);
  const L = new Float32Array(n), R = new Float32Array(n);
  for (const [t, name, opt = {}] of cues) {
    if (!SOUNDS[name]) throw new Error('no sound ' + name);
    const s = SOUNDS[name](opt), g = (opt.gain ?? 1) * GAIN[name], pan = opt.pan ?? 0;
    mixInto(L, s, len(t), g * Math.cos((pan + 1) * Math.PI / 4) * Math.SQRT2);
    mixInto(R, s, len(t), g * Math.sin((pan + 1) * Math.PI / 4) * Math.SQRT2);
  }
  const wl = reverb(L, 0), wr = reverb(R, 1);
  const pcm = Buffer.alloc(44 + n * 4);
  const fadeOut = len(0.6);
  for (let i = 0; i < n; i++) {
    const f = Math.min(1, (n - i) / fadeOut);
    const l = Math.tanh((L[i] + 0.22 * wl[i]) * MASTER) * f, r = Math.tanh((R[i] + 0.22 * wr[i]) * MASTER) * f;
    pcm.writeInt16LE(Math.round(l * 32767), 44 + i * 4);
    pcm.writeInt16LE(Math.round(r * 32767), 46 + i * 4);
  }
  pcm.write('RIFF', 0); pcm.writeUInt32LE(36 + n * 4, 4); pcm.write('WAVEfmt ', 8);
  pcm.writeUInt32LE(16, 16); pcm.writeUInt16LE(1, 20); pcm.writeUInt16LE(2, 22);
  pcm.writeUInt32LE(SR, 24); pcm.writeUInt32LE(SR * 4, 28); pcm.writeUInt16LE(4, 32); pcm.writeUInt16LE(16, 34);
  pcm.write('data', 36); pcm.writeUInt32LE(n * 4, 40);
  return pcm;
}
