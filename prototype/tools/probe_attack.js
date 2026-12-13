// Offline test harness: runs the real engine code outside the browser.
const fs = require('fs'), vm = require('vm'), { execFileSync } = require('child_process');
const SR = 44100;
const ctx = { sampleRate: SR, console, Math, Float32Array, Float64Array, Int16Array, Int32Array, Uint8Array, Uint32Array, Set, Number, Array, Object, JSON };
vm.createContext(ctx);
Object.assign(ctx, vm.runInContext('(function(){' + fs.readFileSync(__dirname + '/../src/engine.js', 'utf8') + '\n;return {ZorpProcessor, zorpAnalyze, zLfoPreset};})()', ctx));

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
function mkF(o) { return Object.assign({ on: false, type: 'svf', cutoff: 1500, res: 0.3, drive: 0, morph: 0, key: 0, mix: 1, n: 3, ratio: 1, vf: 0.3, vo: 0.5, size: 0, in: { osc1: true, osc2: true, pure: true, sub: false }, prev: false }, o || {}); }
const samples = {};
function load(id) {
  if (samples[id]) return samples[id];
  const [L, R] = decode(__dirname + '/../samples/' + id + '.mp3');
  const t = Date.now(); const a = ctx.zorpAnalyze(L, R === L ? L : R, SR);
  console.log(`analyze ${id}: ${(L.length / SR).toFixed(1)}s mono=${a.mono} onsets=${a.onsets.length} ${Date.now() - t}ms`);
  samples[id] = a; return a;
}
function run(name, P, seconds, events, ids) {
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
  console.log(`${name.padEnd(34)} rt=${(ms / 1000 / seconds * 100).toFixed(1)}%cpu p99=${(times.sort((a,b)=>a-b)[Math.floor(times.length*0.99)]||0).toFixed(2)}ms worst=${worst.toFixed(1)}ms peak=${pk.toFixed(2)} rms=${(10 * Math.log10(ss / n + 1e-12)).toFixed(1)}dB nan=${nan} rough=${(rough / Math.max(1, cnt)).toFixed(2)}dB`);
  writeWav(__dirname + '/../out/' + name + '.wav', L, R);
  return { L, R };
}
fs.mkdirSync(__dirname + '/../out', { recursive: true });
const on = (t, note, vel = 100) => ({ t, m: { type: 'noteOn', note, vel } }), off = (t, note) => ({ t, m: { type: 'noteOff', note } });
// attack probe: click = biggest sample jump relative to steady peak; burst = peak in first 25ms vs steady peak
function probe(name, P, evs, onsets) {
  const r = run(name, P, 3, evs, []);
  let steady = 0; for (let i = Math.floor(0.3 * SR); i < Math.floor(0.45 * SR); i++) steady = Math.max(steady, Math.abs(r.L[i]));
  const out = onsets.map(t => { const i0 = Math.floor(t * SR); let pk = 0, jump = 0; for (let i = i0; i < i0 + Math.floor(0.025 * SR); i++) { pk = Math.max(pk, Math.abs(r.L[i])); jump = Math.max(jump, Math.abs(r.L[i] - r.L[i - 1])); } return `t${t}: pk×${(pk / steady).toFixed(2)} jump=${jump.toFixed(3)}`; });
  console.log('   ', name, 'steady', steady.toFixed(2), '|', out.join('  '));
}
const modes = [['poly', { voices: 8, mode: 'poly' }], ['mono', { voices: 1, mode: 'mono' }], ['legato', { voices: 1, mode: 'legato' }]];
if (0) for (const [tag, setup] of [['saw', P => { P.osc1.on = true; P.osc1.ph.offset = 0.5; }], ['saw+sub', P => { P.osc1.on = true; P.sub.on = true; }], ['sawfast', P => { P.osc1.on = true; P.env.a = 0.0015; P.osc2.on = true; P.osc2.ph.offset = 1; }]]) {
  for (const [m, pl] of modes) {
    // overlapping (legato playing) and detached
    let P = baseParams(); setup(P); P.play = Object.assign({ glide: 0, slope: 0.5, glideMode: 'always', velAmp: 0.3, prio: 'last' }, pl);
    probe(`${tag}_${m}_overlap`, P, [on(0, 48), on(0.5, 52), off(0.55, 48), on(1.0, 55), off(1.05, 52), off(1.6, 55)], [0, 0.5, 1.0]);
    P = baseParams(); setup(P); P.play = Object.assign({ glide: 0, slope: 0.5, glideMode: 'always', velAmp: 0.3, prio: 'last' }, pl);
    probe(`${tag}_${m}_detached`, P, [on(0, 48), off(0.45, 48), on(0.5, 52), off(0.95, 52), on(1.0, 55), off(1.6, 55)], [0, 0.5, 1.0]);
  }
}
console.log('--- real UI params');
if (0) for (const f of ['init', 'Legato_lead']) {
  for (const [m, pl] of modes) for (const comp of [false, true]) {
    const P = JSON.parse(fs.readFileSync('/tmp/p_' + f + '.json')); Object.assign(P.play, pl); P.comp.on = comp;
    probe(`${f}_${m}_comp${comp ? 1 : 0}_det`, P, [on(0, 60), off(0.45, 60), on(0.5, 64), off(0.95, 64), on(1.0, 67), off(1.6, 67)], [0, 0.5, 1.0]);
    const P2 = JSON.parse(fs.readFileSync('/tmp/p_' + f + '.json')); Object.assign(P2.play, pl); P2.comp.on = comp;
    probe(`${f}_${m}_comp${comp ? 1 : 0}_ovl`, P2, [on(0, 60), on(0.5, 64), off(0.55, 60), on(1.0, 67), off(1.05, 64), off(1.6, 67)], [0, 0.5, 1.0]);
  }
}
console.log('--- sine click test (2nd diff, ×steady)');
function clickProbe(name, P, evs, onsets) {
  const r = run(name, P, 2, evs, []), d2 = i => Math.abs(r.L[i] - 2 * r.L[i - 1] + r.L[i - 2]);
  let base = 1e-9; for (let i = Math.floor(0.3 * SR); i < Math.floor(0.45 * SR); i++) base = Math.max(base, d2(i));
  console.log('   ', name.padEnd(28), onsets.map(t => { let m = 0, at = 0; for (let i = Math.floor(t * SR) - 64; i < Math.floor((t + 0.03) * SR); i++) if (d2(i) > m) { m = d2(i); at = i; } return `t${t}:×${(m / base).toFixed(1)}@${((at / SR - t) * 1000).toFixed(1)}ms`; }).join('  '));
  return r;
}
if (0) for (const [m, pl] of modes) for (const att of [0.005, 0.0015]) for (const sub of [false, true]) {
  const P = JSON.parse(fs.readFileSync('/tmp/p_init.json')); Object.assign(P.play, pl); P.osc1.ph.offset = 0; P.env.a = att; P.sub.on = sub;
  clickProbe(`sine_${m}_a${att}_sub${+sub}`, P, [on(0, 57), on(0.5, 60), off(0.52, 57), on(0.8, 64), off(0.82, 60), off(1.0, 64), on(1.2, 67), off(1.5, 67)], [0.5, 0.8, 1.2]);
}
console.log('--- sample mono (crossfade path)');
{ const P = JSON.parse(fs.readFileSync('/tmp/p_init.json')); Object.assign(P.play, { voices: 1, mode: 'mono' }); P.osc1.mode = 'sample'; P.osc1.sample = 'pad_dm9'; P.osc1.ph.rate = 1;
  const p = new ctx.ZorpProcessor(); p.onMsg({ type: 'sample', id: 'pad_dm9', data: load('pad_dm9') });
  const r = run('sample_mono', P, 1.6, [on(0, 48), on(0.5, 52), off(0.55, 48), on(1.0, 55), off(1.05, 52), off(1.6, 55)], ['pad_dm9']); for (const t of [0.5, 1.0]) { let mj = 0, base = 0; const i0 = Math.floor(t * SR); for (let i = i0 - 4000; i < i0 - 500; i++) base = Math.max(base, Math.abs(r.L[i] - r.L[i - 1])); for (let i = i0; i < i0 + 1000; i++) mj = Math.max(mj, Math.abs(r.L[i] - r.L[i - 1])); console.log('    t' + t, 'max step after/before', (mj / base).toFixed(2)); } }
console.log('--- switch declick: turn drive on mid-note');
{ const P = JSON.parse(fs.readFileSync('/tmp/p_init.json')); P.osc1.ph.offset = 0;
  const p = new ctx.ZorpProcessor(); p.onMsg({ type: 'params', params: P }); p.onMsg({ type: 'noteOn', note: 45, vel: 100 });
  const oL = new Float32Array(128), oR = new Float32Array(128), L = [];
  for (let b = 0; b < 400; b++) { if (b === 200) { const Q = JSON.parse(JSON.stringify(P)); Q.xdrv.on = true; Q.xdrv.char = 'fuzz'; Q.xdrv.drive = 0.8; p.onMsg({ type: 'params', params: Q }); } p.process([], [[oL, oR]]); L.push(...oL); }
  let mj = 0, at = 0; for (let i = 199 * 128; i < 210 * 128; i++) { const d = Math.abs(L[i] - 2 * L[i - 1] + L[i - 2]); if (d > mj) { mj = d; at = i; } }
  let base = 0; for (let i = 300 * 128; i < 350 * 128; i++) base = Math.max(base, Math.abs(L[i] - 2 * L[i - 1] + L[i - 2]));
  console.log('    switch kink ×' + (mj / base).toFixed(1), 'at', ((at - 200 * 128) / SR * 1000).toFixed(1) + 'ms', 'min level in dip', Math.min(...L.slice(200 * 128, 205 * 128).map(Math.abs)).toFixed(3)); }
console.log('--- limiter: hot chord');
{ const P = JSON.parse(fs.readFileSync('/tmp/p_init.json')); P.master = 1; P.osc2.on = true; P.sub.on = true; P.sub.level = 1;
  const r = run('lim_hot', P, 1.5, [36, 43, 48, 52, 55, 60].map(n => on(0, n, 127)), []); let pk = 0, over = 0; for (const v of r.L) { pk = Math.max(pk, Math.abs(v)); if (Math.abs(v) > 0.9) over++; } console.log('    peak', pk.toFixed(3), 'samples >0.9:', over); }
