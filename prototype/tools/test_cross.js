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
const base = (x, src2) => { const P = baseParams(); P.osc1.on = true; P.osc1.ph.offset = 0.5; P.osc1.ph.rate = 0; P.osc2.on = true; P.osc2.ph.offset = 0.75; P.osc2.ph.rate = 0; P.osc2.semi = 7; P.osc2.srcOnly = true; P.osc1.x = Object.assign({ on: true, type: 'cross', a: 0.7, b: 0.5, src: 'auto' }, x); if (src2) Object.assign(P.osc2, src2); return P; };
const ref = run('ref', (() => { const P = baseParams(); P.osc1.on = true; P.osc1.ph.offset = 0.5; P.osc1.ph.rate = 0; return P; })(), 0.8, [on(0, 45)], [], true);
console.log('reference saw A2 rms', ref.rms.toFixed(1), ' H1', dB(gz(ref.L, 110, 0.3 * SR, 0.7 * SR)));
console.log('--- spectral modes (carrier saw A2 ← square a 5th up, source only)');
for (const t of ['cross', 'vocode', 'max', 'mean', 'sum', 'diff', 'ileave', 'xmorph', 'resize']) {
  const r = run('x', base({ type: t, a: 0.8, b: 0.7 }), 0.8, [on(0, 45)], [], true);
  console.log(`  ${t.padEnd(7)} rms ${r.rms.toFixed(1)}  H1 ${dB(gz(r.L, 110, 0.3 * SR, 0.7 * SR))}  H2 ${dB(gz(r.L, 220, 0.3 * SR, 0.7 * SR))}  H3 ${dB(gz(r.L, 330, 0.3 * SR, 0.7 * SR))}  nan ${r.nan}`);
}
console.log('--- source only really silences osc2 (cross off): osc2 square @164.8 Hz level');
{ const P = base({ on: false }); const r = run('so', P, 0.8, [on(0, 45)], [], true); const P2 = base({ on: false }); P2.osc2.srcOnly = false; const r2 = run('so2', P2, 0.8, [on(0, 45)], [], true); console.log(`  srcOnly ${dB(gz(r.L, 164.81, 0.3 * SR, 0.7 * SR))} dB   audible ${dB(gz(r2.L, 164.81, 0.3 * SR, 0.7 * SR))} dB`); }
console.log('--- FM: sine carrier A3 ← sine mod same pitch (index rises with amount)');
for (const a of [0.2, 0.5, 0.9]) { const P = base({ type: 'fm', a, b: 0 }, { semi: 0, ph: Object.assign({}, baseParams().osc2.ph, { offset: 0, rate: 0 }) }); P.osc1.ph.offset = 0; const r = run('fm', P, 0.8, [on(0, 57)], [], true); console.log(`  amt ${a}: H1 ${dB(gz(r.L, 220, 0.3 * SR, 0.7 * SR))}  H2 ${dB(gz(r.L, 440, 0.3 * SR, 0.7 * SR))}  H3 ${dB(gz(r.L, 660, 0.3 * SR, 0.7 * SR))}  H5 ${dB(gz(r.L, 1100, 0.3 * SR, 0.7 * SR))}  rms ${r.rms.toFixed(1)} nan ${r.nan}`); }
console.log('--- ring: sine 220 × sine 330 → 110 + 550');
{ const P = base({ type: 'ring', a: 1, b: 0 }, { semi: 7, ph: Object.assign({}, baseParams().osc2.ph, { offset: 0, rate: 0 }) }); P.osc1.ph.offset = 0; const r = run('ring', P, 0.8, [on(0, 57)], [], true); const f2 = 220 * Math.pow(2, 7 / 12); console.log(`  220 ${dB(gz(r.L, 220, 0.3 * SR, 0.7 * SR))}  diff ${dB(gz(r.L, f2 - 220, 0.3 * SR, 0.7 * SR))}  sum ${dB(gz(r.L, f2 + 220, 0.3 * SR, 0.7 * SR))}  rms ${r.rms.toFixed(1)}`); }
console.log('--- hard sync: carrier saw 2 octaves above, synced to source at A2 → pitch follows the source');
for (const on_ of [false, true]) { const P = base({ on: on_, type: 'sync', a: 1, b: 0.3 }, { semi: 0, oct: 0 }); P.osc1.oct = 1; P.osc1.semi = 4; const r = run('sync', P, 0.8, [on(0, 45)], [], true); console.log(`  sync ${on_ ? 'ON ' : 'off'}: 110 Hz (source pitch) ${dB(gz(r.L, 110, 0.3 * SR, 0.7 * SR))}  · carrier's own 277.2 Hz ${dB(gz(r.L, 277.18, 0.3 * SR, 0.7 * SR))}  rms ${r.rms.toFixed(1)} nan ${r.nan}`); }
console.log('--- cycles / impose');
{ const r = run('cyc', base({ type: 'cycles', a: 1, b: 0.3 }), 0.8, [on(0, 45)], [], true); console.log(`  cycles: rms ${r.rms.toFixed(1)} nan ${r.nan} · sub-octave 55 Hz ${dB(gz(r.L, 55, 0.3 * SR, 0.7 * SR))}`); }
{ const P = base({ type: 'impose', a: 1, b: 0.2, src: 'pure' }); P.osc2.on = false; P.pure.on = true; P.pure.sample = 'drums_loop96'; P.pure.ph.mode = 'run'; P.pure.ph.rate = 1; const r = run('imp', P, 2, [on(0, 45)], ['drums_loop96'], true); let mx = 0, mn = 1; for (let t = 0.3; t < 1.9; t += 0.02) { let e = 0; for (let i = Math.floor(t * SR); i < Math.floor((t + 0.02) * SR); i++) e += r.L[i] ** 2; e = Math.sqrt(e / (0.02 * SR)); mx = Math.max(mx, e); mn = Math.min(mn, e); } console.log(`  impose (drum loop → saw): loudness swing ${dB(mx / Math.max(1e-6, mn))} dB, nan ${r.nan}`); }
console.log('--- vocode with the spoken sample in osc2 (sample mode, source only)');
{ const P = base({ type: 'vocode', a: 1, b: 0.5 }, { mode: 'sample', sample: 'spoken_schiller', semi: 0, ph: Object.assign({}, baseParams().osc2.ph, { rate: 1, offset: 0 }) }); const r = run('voc', P, 2, [on(0, 45)], ['spoken_schiller']); }
console.log('--- CPU: 8 notes, osc1 ← osc2 vocode + FM lane, osc2 sample source');
{ const P = base({ type: 'vocode', a: 1 }, { mode: 'sample', sample: 'sung_manger', ph: Object.assign({}, baseParams().osc2.ph, { rate: 1 }) }); P.osc1.x2 = { on: true, type: 'fm', a: 0.4, b: 0.5, src: 'auto' }; const ev = []; [45, 48, 52, 55, 57, 60, 64, 67].forEach((m, i) => ev.push(on(i * 0.02, m))); run('cross_stress_8v', P, 2, ev, ['sung_manger']); }
