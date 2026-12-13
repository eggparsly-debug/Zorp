// Offline test harness: runs the real engine code outside the browser.
const fs = require('fs'), vm = require('vm'), { execFileSync } = require('child_process');
const SR = 44100;
const ctx = { sampleRate: SR, console, Math, Float32Array, Float64Array, Int16Array, Int32Array, Uint8Array, Uint32Array, Set, Number, Array, Object, JSON };
vm.createContext(ctx);
Object.assign(ctx, vm.runInContext('(function(){' + fs.readFileSync(__dirname + '/../src/engine.js', 'utf8') + '\n;return {ZorpProcessor, zorpAnalyze, zLfoPreset, zFWarpList, zCard, zShapeCoefs, ZCARD_LIST, zCardRegister};})()', ctx));

function decode(file) {
  const buf = execFileSync('ffmpeg', ['-hide_banner', '-loglevel', 'error', '-i', file, '-f', 'f32le', '-ar', String(SR), '-ac', '2', '-'], { maxBuffer: 1 << 28 });
  const f = new Float32Array(buf.buffer, buf.byteOffset, buf.length / 4);
  const n = f.length / 2, L = new Float32Array(n), R = new Float32Array(n);
  let same = true;
  for (let i = 0; i < n; i++) { L[i] = f[2 * i]; R[i] = f[2 * i + 1]; if (same && Math.abs(L[i] - R[i]) > 1e-6) same = false; }
  return same ? [L, L] : [L, R];
}
function writeWav(path, L, R) {
  const n = L.length, b = Buffer.alloc(44 + n * 4);
  b.write('RIFF', 0); b.writeUInt32LE(36 + n * 4, 4); b.write('WAVEfmt ', 8); b.writeUInt32LE(16, 16); b.writeUInt16LE(1, 20); b.writeUInt16LE(2, 22);
  b.writeUInt32LE(SR, 24); b.writeUInt32LE(SR * 4, 28); b.writeUInt16LE(4, 32); b.writeUInt16LE(16, 34); b.write('data', 36); b.writeUInt32LE(n * 4, 40);
  for (let i = 0; i < n; i++) { b.writeInt16LE(Math.max(-32767, Math.min(32767, L[i] * 32767)) | 0, 44 + i * 4); b.writeInt16LE(Math.max(-32767, Math.min(32767, R[i] * 32767)) | 0, 46 + i * 4); }
  fs.writeFileSync(path, b);
}
const SHMAP = { saw_up: 'Saw up', saw_down: 'Saw down', tri: 'Triangle', sine: 'Sine', rnd_step: 'Random steps', rnd_smooth: 'Random smooth' };
const ph = (o) => { const r = Object.assign({ shape: 'saw_up', rateMode: 'x', rate: 1, sync: '1/1', offset: 0, mode: 'trigger', once: false, start: 0, end: 1 }, o); Object.assign(r, ctx.zLfoPreset(SHMAP[r.shape])); return r; };
function baseParams() {
  return {
    master: 0.8, bpm: 120, velSens: 0.3, env: { dl: 0, a: 0.005, h: 0, d: 0.3, s: 0.8, r: 0.3, ac: 0, dc: -4, rc: -4 },
    osc1: { on: false, mode: 'shape', sample: '', level: 0.8, pan: 0, oct: 0, semi: 0, fine: 0, trig: 'hit', formant: 0, preserve: true, tone: 1, noise: 1, trans: 1, ph: ph({ rate: 0, offset: 0.5, rateMode: 'hz' }) },
    osc2: { on: false, mode: 'shape', sample: '', level: 0.8, pan: 0, oct: 0, semi: 0, fine: 0, trig: 'hit', formant: 0, preserve: true, tone: 1, noise: 1, trans: 1, ph: ph({ rate: 0, offset: 0.5, rateMode: 'hz' }) },
    sub: { on: false, level: 0.5, oct: 1, round: 0 },
    pure: { on: false, sample: '', mode: 'glide', level: 0.8, pan: 0, trig: 'hit', ph: ph({}) },
    guard: { smooth: true, monobass: true, limiter: true },
    f1: mkF(), f2: mkF(), f3: mkF(), f4: mkF(), f5: mkF(), f6: mkF()
  };
}
function mkF(o) { return Object.assign({ on: false, type: 'svf', cutoff: 1500, res: 0.3, drive: 0, morph: 0, key: 0, mix: 1, n: 3, ratio: 1, vf: 0.3, vo: 0.5, size: 0, in: { osc1: true, osc2: true, pure: true, sub: false }, prev: false, warp: 'none', wamt: 0.5 }, o || {}); }
const samples = {};
function load(id) {
  if (samples[id]) return samples[id];
  const [L, R] = decode(__dirname + '/../samples/' + id + '.mp3');
  const t = Date.now(); const a = ctx.zorpAnalyze(L, R === L ? L : R, SR);
  console.log(`analyze ${id}: ${(L.length / SR).toFixed(1)}s mono=${a.mono} onsets=${a.onsets.length} ${Date.now() - t}ms`);
  samples[id] = a; return a;
}
function run(name, P, seconds, events, ids, quiet) {
  const p = new ctx.ZorpProcessor();
  for (const id of ids) p.onMsg({ type: 'sample', id, data: load(id) });
  p.onMsg({ type: 'params', params: P });
  const n = Math.floor(seconds * SR / 128) * 128, L = new Float32Array(n), R = new Float32Array(n);
  const oL = new Float32Array(128), oR = new Float32Array(128);
  let t0 = process.hrtime.bigint(), worst = 0; const times = [];
  for (let b = 0; b < n / 128; b++) {
    const time = b * 128 / SR;
    for (const e of events) if (!e.done && e.t <= time) { e.done = true; p.onMsg(e.m); }
    const s = process.hrtime.bigint();
    p.process([], [[oL, oR]]);
    const d = Number(process.hrtime.bigint() - s) / 1e6; if (b > SR / 128 && d > worst) worst = d; if (b > SR / 128) times.push(d);
    L.set(oL, b * 128); R.set(oR, b * 128);
  }
  const ms = Number(process.hrtime.bigint() - t0) / 1e6;
  let nan = 0, pk = 0, ss = 0; for (let i = 0; i < n; i++) { const v = L[i]; if (!Number.isFinite(v)) nan++; pk = Math.max(pk, Math.abs(v)); ss += v * v; }
  // roughness: 5 ms RMS frames, mean abs change in dB between neighbours (lower = steadier)
  const fr = Math.floor(0.005 * SR), db = [];
  for (let i = 0; i + fr <= n; i += fr) { let s = 0; for (let j = i; j < i + fr; j++) s += L[j] * L[j] + R[j] * R[j]; db.push(10 * Math.log10(s / fr + 1e-12)); }
  let rough = 0, cnt = 0; for (let i = 1; i < db.length; i++) if (db[i] > -60 && db[i - 1] > -60) { rough += Math.abs(db[i] - db[i - 1]); cnt++; }
  const res = { cpu: ms / 1000 / seconds * 100, rms: 10 * Math.log10(ss / n + 1e-12), peak: pk, nan };
  if (!quiet) console.log(`${name.padEnd(34)} rt=${(ms / 1000 / seconds * 100).toFixed(1)}%cpu p99=${(times.sort((a,b)=>a-b)[Math.floor(times.length*0.99)]||0).toFixed(2)}ms worst=${worst.toFixed(1)}ms peak=${pk.toFixed(2)} rms=${(10 * Math.log10(ss / n + 1e-12)).toFixed(1)}dB nan=${nan} rough=${(rough / Math.max(1, cnt)).toFixed(2)}dB`);
  if (!quiet) writeWav(__dirname + '/../out/' + name + '.wav', L, R);
  return Object.assign({ L, R }, res);
}
fs.mkdirSync(__dirname + '/../out', { recursive: true });
const on = (t, note, vel = 100) => ({ t, m: { type: 'noteOn', note, vel } }), off = (t, note) => ({ t, m: { type: 'noteOff', note } });
const gz = (L, f, i0, i1) => { let c = 0, s = 0; for (let i = i0; i < i1; i++) { const w = 2 * Math.PI * f * i / SR; c += L[i] * Math.cos(w); s += L[i] * Math.sin(w); } return 2 * Math.hypot(c, s) / (i1 - i0); };
const dB = x => (20 * Math.log10(x + 1e-9)).toFixed(0);
const pureP = (m, m2, smp) => { const P = baseParams(); P.pure.on = true; P.pure.sample = smp || 'sung_manger'; P.pure.mode = 'glide'; P.pure.ph.mode = 'trigger'; P.pure.ph.rate = 1; P.pure.morph = Object.assign({ type: 'none', a: 0.5, b: 0.5, smp: 'drums_loop96' }, m || {}); if (m2) P.pure.morph2 = m2; return P; };
const ids = ['sung_manger', 'drums_loop96', 'spoken_schiller'];
const r0 = run('p0', pureP(), 2.5, [on(0, 57)], ids, true);
console.log('reference sung_manger rms', r0.rms.toFixed(1), 'nan', r0.nan);
const T = ['freeze', 'blur', 'trace', 'arp', 'shift', 'stretch', 'drunk', 'shuffle', 'weave', 'accu', 'exag', 'lock', 'tune', 'layers', 'tshape', 'tswap', 'grain', 'stutter', 'elastic'];
for (const t of T) {
  const rows = [];
  for (const a of [0.2, 0.8]) { const r = run('p', pureP({ type: t, a, b: 0.6 }), 2.5, [on(0, 57)], ids, true); rows.push(`a=${a}: rms ${r.rms.toFixed(1)} peak ${r.peak.toFixed(2)}${r.nan ? ' NAN ' + r.nan : ''}`); }
  console.log('  ' + t.padEnd(8) + rows.join('  |  '));
}
console.log('--- lock to note: sung sample, note A2 (110 Hz) → energy at 110·k vs between');
for (const a of [0, 1]) { const r = run('lk', pureP({ type: 'lock', a }), 2.5, [on(0, 45)], ids, true); let h = 0, m = 0; for (let k = 2; k <= 8; k++) { h += gz(r.L, 110 * k, 0.5 * SR, 2.2 * SR) ** 2; m += gz(r.L, 110 * (k + 0.5), 0.5 * SR, 2.2 * SR) ** 2; } console.log(`  lock ${a}: harmonic/between energy ratio ${(10 * Math.log10(h / Math.max(1e-12, m))).toFixed(1)} dB`); }
console.log('--- CPU: 8 voices, freeze + lock, trigger playheads');
{ const P = pureP({ type: 'freeze', a: 0.7, b: 0.3 }, { type: 'lock', a: 1, b: 0.5 }); const ev = []; [45, 48, 52, 55, 57, 60, 64, 67].forEach((m, i) => ev.push(on(i * 0.05, m))); run('pure_morph_8v', P, 2.5, ev, ids); }
{ const P = pureP({ type: 'grain', a: 0.9, b: 0.8 }, { type: 'blur', a: 1, b: 0.5 }); const ev = []; [45, 48, 52, 55, 57, 60, 64, 67].forEach((m, i) => ev.push(on(i * 0.05, m))); run('pure_grain_blur_8v', P, 2.5, ev, ids); }
