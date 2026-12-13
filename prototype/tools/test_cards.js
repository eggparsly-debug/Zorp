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
const q = (P, f) => { const r = run('c', P, 0.6, [on(0, f)], [], true); return r; };
const gz = (L, f, i0, i1) => { let c = 0, s = 0; for (let i = i0; i < i1; i++) { const w = 2 * Math.PI * f * i / SR; c += L[i] * Math.cos(w); s += L[i] * Math.sin(w); } return 2 * Math.hypot(c, s) / (i1 - i0); };
const mk = (cards, trans, pos) => { const P = baseParams(); P.osc1.on = true; P.osc1.cards = cards; P.osc1.gaps = trans; P.osc1.ph.offset = pos; P.osc1.ph.rate = 0; return P; };
console.log('--- every card alone (A2, A4)');
for (const [id, short] of ctx.ZCARD_LIST) { const a = q(mk([id], [], 0), 45), b = q(mk([id], [], 0), 69); console.log(`  ${short.padEnd(5)} rms ${a.rms.toFixed(1)} / ${b.rms.toFixed(1)}  nan ${a.nan + b.nan}`); }
console.log('--- transitions saw→square: level across the gap (0 / .25 / .5 / .75 / 1)');
for (const tr of ['blend', 'spectral', 'wipe', 'step']) console.log('  ' + tr.padEnd(9), [0, 0.25, 0.5, 0.75, 1].map(p => q(mk(['saw', 'square'], [tr], p), 45).rms.toFixed(1)).join('  '));
console.log('  pwm (square→pulse spectral)', [0, 0.5, 1].map(p => q(mk(['square', 'pulse'], ['spectral'], p), 45).rms.toFixed(1)).join('  '));
console.log('--- default line still = old line at 0/.25/.5/.75/1 (rms)', [0, 0.25, 0.5, 0.75, 1].map(p => { const P = baseParams(); P.osc1.on = true; P.osc1.ph.offset = p; P.osc1.ph.rate = 0; return q(P, 45).rms.toFixed(1); }).join('  '));
console.log('--- scrolling 8 voices through a 6-card line, all spectral / wipe');
for (const tr of ['blend', 'spectral', 'wipe']) { const P = mk(['sine', 'vocal', 'buzz', 'organ', 'dsaw', 'hollow'], [tr, tr, tr, tr, tr], 0); P.osc1.ph.rate = 1; P.osc1.ph.mode = 'run'; P.osc2.on = true; Object.assign(P.osc2, { cards: P.osc1.cards, gaps: P.osc1.gaps }); P.osc2.ph.rate = 0.7; const ev = []; [36, 43, 48, 52, 55, 60, 64, 67].forEach((m, i) => ev.push(on(i * 0.02, m))); run('cards_scroll_8v_' + tr, P, 2, ev, []); }
console.log('--- spectral warps on saw (rms at 0.2 / 0.5 / 0.8)');
for (const w of ['tilt', 'oddeven', 'formant', 'smear', 'stretch', 'comb', 'disperse']) console.log('  ' + w.padEnd(9), [0.2, 0.5, 0.8].map(a => { const P = mk(['saw'], [], 0); P.osc1.warp = w; P.osc1.warpAmt = a; const r = q(P, 45); return r.rms.toFixed(1) + (r.nan ? ' NAN' : ''); }).join('  '));
console.log('--- user card');
{ const m = new Float32Array(401), p = new Float32Array(401); for (let k = 1; k <= 400; k++) { m[k] = k % 3 ? 1 / k : 0; p[k] = -Math.PI / 2; } ctx.zCardRegister('u:test', 'TEST', m, p);
  const P = mk(['saw', 'u:test'], ['spectral'], 1); const r = q(P, 45); console.log('  user card rms', r.rms.toFixed(1), 'nan', r.nan); }
console.log('--- bass lock');
{ // weak fundamental: tilt bright on saw at A1
  { const m = new Float32Array(401), p = new Float32Array(401); m[1] = 0.1; m[2] = 1; m[3] = 0.8; for (let k = 4; k <= 400; k++) m[k] = 0.5 / k; p.fill(-Math.PI / 2); ctx.zCardRegister('u:weak', 'WEAK', m, p); }
  for (const bl of [false, true]) { const P = mk(['u:weak'], [], 0); P.guard.basslock = bl; const r = run('bl', P, 0.8, [on(0, 33)], [], true); const f = 55, h1 = gz(r.L, f, 0.3 * SR, 0.7 * SR), h2 = gz(r.L, 2 * f, 0.3 * SR, 0.7 * SR), h3 = gz(r.L, 3 * f, 0.3 * SR, 0.7 * SR); console.log(`  fund guard ${bl ? 'ON ' : 'off'}: H1 ${(20 * Math.log10(h1)).toFixed(1)} dB  H2 ${(20 * Math.log10(h2)).toFixed(1)}  H3 ${(20 * Math.log10(h3)).toFixed(1)}`); }
  // phase lock: same note twice, compare the two onsets
  for (const bl of [false, true]) { const P = mk(['saw'], [], 0); P.guard.basslock = bl; P.sub.on = true; P.play = { voices: 1, mode: 'poly', glide: 0, velAmp: 0 }; const T2 = 480 * 128 / SR; const r = run('pl', P, 2.2, [on(0, 33), off(0.3, 33), on(T2, 33)], [], true); const a = 0, b = 480 * 128, N = Math.floor(0.03 * SR); let d = 0, e = 0; for (let i = 0; i < N; i++) { d += (r.L[a + i] - r.L[b + i]) ** 2; e += r.L[a + i] ** 2; } console.log(`  phase lock ${bl ? 'ON ' : 'off'}: onset difference ${(10 * Math.log10(d / e + 1e-12)).toFixed(1)} dB (lower = more identical)`); }
  // split drive: fundamental under metal drive
  for (const bl of [false, true]) { const P = mk(['saw'], [], 0); P.guard.basslock = bl; P.xdrv = { on: true, char: 'metal', drive: 0.9, stages: 3, vel: 0, gate: -90, level: 0 }; const r = run('sd', P, 0.8, [on(0, 28), on(0, 35)], [], true); const h1 = gz(r.L, 41.2, 0.3 * SR, 0.7 * SR), diff = gz(r.L, 61.7 - 41.2, 0.3 * SR, 0.7 * SR); console.log(`  split drive ${bl ? 'ON ' : 'off'}: E1 fundamental ${(20 * Math.log10(h1)).toFixed(1)} dB · difference tone ${(20 * Math.log10(diff)).toFixed(1)} dB`); }
  // resonance snap
  for (const bl of [false, true]) { const P = mk(['saw'], [], 0); P.guard.basslock = bl; P.f1 = mkF({ on: true, type: 'ladder', cutoff: 150, res: 0.85, key: 0 }); const r = run('rs', P, 0.8, [on(0, 33)], [], true); let best = 0, bk = 0; for (let k = 1; k <= 8; k++) { const h = gz(r.L, 55 * k, 0.3 * SR, 0.7 * SR); if (h > best) { best = h; bk = k; } } const hm = gz(r.L, 55 * 2.73, 0.3 * SR, 0.7 * SR); console.log(`  res snap ${bl ? 'ON ' : 'off'}: loudest harmonic H${bk} · energy between harmonics ${(20 * Math.log10(hm / best + 1e-9)).toFixed(1)} dB re loudest`); }
  { const P = mk(['saw'], [], 0); P.guard.basslock = true; P.osc2.on = true; P.osc1.warp = 'tilt'; P.osc1.warpAmt = 1; P.xdrv = { on: true, char: 'metal', drive: 0.8, stages: 2, vel: 0, gate: -90, level: 0 }; P.f1 = mkF({ on: true, type: 'ladder', cutoff: 300, res: 0.7 }); const ev = []; [24, 28, 31, 33, 36, 40, 43, 45].forEach((m, i) => ev.push(on(i * 0.02, m))); run('basslock_stress_8v', P, 2, ev, []); }
}
