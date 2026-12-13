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
const saw = () => { const P = baseParams(); P.osc1.on = true; P.osc1.ph.offset = 0.5; P.osc1.ph.rate = 0; return P; };
const ref = run('ref', saw(), 0.8, [on(0, 45)], [], true); console.log('ref saw rms', ref.rms.toFixed(1));
console.log('--- noise colours / tone (level-matched vs saw ref)');
for (const color of ['white', 'pink', 'brown', 'blue']) for (const tone of [-0.8, 0, 0.8]) {
  const P = baseParams(); P.noise = { on: true, color, tone, level: 0.8, width: 0.5 }; const r = run('nz', P, 0.8, [on(0, 45)], [], true);
  console.log(`  ${color.padEnd(6)} tone ${String(tone).padEnd(5)} rms ${r.rms.toFixed(1)} peak ${r.peak.toFixed(2)} nan ${r.nan}`);
}
console.log('--- noise / sub as cross sources (osc1 saw carrier)');
for (const [src, t] of [['noise', 'ring'], ['noise', 'vocode'], ['noise', 'fm'], ['noise', 'impose'], ['noise', 'sync'], ['noise', 'cycles'], ['noise', 'cross'], ['sub', 'fm'], ['sub', 'ring'], ['sub', 'sync'], ['sub', 'cross'], ['sub', 'cycles']]) {
  const P = saw(); P.noise = { on: true, color: 'pink', tone: 0, level: 0.8, width: 0.5, srcOnly: true }; P.sub.on = true; P.sub.srcOnly = true; P.osc1.x = { on: true, type: t, a: 0.8, b: 0.5, src };
  const r = run('xs', P, 0.8, [on(0, 45)], [], true); console.log(`  ${src.padEnd(5)} ${t.padEnd(7)} rms ${r.rms.toFixed(1)} nan ${r.nan} cpu ${r.cpu.toFixed(1)}%`);
}
{ const P = saw(); P.sub.on = true; P.sub.srcOnly = true; const r = run('so', P, 0.8, [on(0, 45)], [], true); console.log('  sub srcOnly: 55 Hz', dB(gz(r.L, 55, 0.3 * SR, 0.7 * SR)), '(sub on:', dB(gz(run('so2', (() => { const Q = saw(); Q.sub.on = true; return Q; })(), 0.8, [on(0, 45)], [], true).L, 55, 0.3 * SR, 0.7 * SR)) + ')'); }
console.log('--- arp on osc1.semi: exact semitones');
{ const P = saw(); P.osc1.ph.offset = 0; P.mk = { lfo1: { kind: 'arp', arp: { steps: [0, 7, 12, null], len: 4, rateMode: 'hz', rate: 4, mode: 'trigger' } } };
  P.mods = [{ src: 'lfo1', path: 'osc1.semi', amt: 0.3, min: -24, max: 24, curve: 'lin' }];
  const r = run('arp', P, 1, [on(0, 45)], [], true); const seg = k => [110, 164.81, 220].map(f => dB(gz(r.L, f, Math.round((k * 0.25 + 0.05) * SR), Math.round((k * 0.25 + 0.2) * SR)))).join('/');
  console.log('  step0', seg(0), ' step1', seg(1), ' step2', seg(2), ' step3(hold)', seg(3), ' (110/164.8/220 dB)'); }
console.log('--- step seq on filter cutoff, env as LFO, LFO slot as envelope');
{ const P = saw(); P.f1.on = true; P.mk = { env2: { kind: 'seq', seq: { steps: [0, 1, 0.3, 0.8], len: 4, rateMode: 'sync', sync: '1/16', rate: 1, smooth: 0.2, mode: 'run' } }, lfo2: { kind: 'env', env: { dl: 0, a: 0.2, h: 0, d: 0.3, s: 0.5, r: 0.3, ac: 0, dc: -4, rc: -4 } } };
  P.mods = [{ src: 'env2', path: 'f1.cutoff', amt: 0.4, min: 20, max: 20000, curve: 'log' }, { src: 'lfo2', path: 'osc1.level', amt: -0.5, min: 0, max: 1, curve: 'lin' }];
  const r = run('seq', P, 1.5, [on(0, 45), on(0.1, 52), off(1.2, 45), off(1.2, 52)], [], true); console.log(`  rms ${r.rms.toFixed(1)} nan ${r.nan} rough-ok peak ${r.peak.toFixed(2)}`); }
console.log('--- microtuning: 19-EDO, note 61 should be 63.16 cents... (1 step = 63.16c)');
{ const P = saw(); P.osc1.ph.offset = 0; const c = []; for (let i = 1; i <= 19; i++) c.push(i * 1200 / 19); P.tuning = { on: true, cents: c, base: 60 };
  const r = run('tun', P, 0.8, [on(0, 61)], [], true); const f = 261.626 * Math.pow(2, 1 / 19); console.log(`  tuned f ${f.toFixed(1)}: ${dB(gz(r.L, f, 0.3 * SR, 0.7 * SR))} dB vs 12-TET C# ${dB(gz(r.L, 277.18, 0.3 * SR, 0.7 * SR))} dB`); }
console.log('--- master EQ / width');
{ const P = saw(); P.meq = { on: true, low: 6, lowF: 150, mid: 0, midF: 1000, midQ: 0.7, high: -6, highF: 5000, width: 1.5 }; const r = run('meq', P, 0.8, [on(0, 45)], [], true);
  console.log(`  H1 ${dB(gz(r.L, 110, 0.3 * SR, 0.7 * SR))} (ref ${dB(gz(ref.L, 110, 0.3 * SR, 0.7 * SR))})  H60 ${dB(gz(r.L, 6600, 0.3 * SR, 0.7 * SR))} (ref ${dB(gz(ref.L, 6600, 0.3 * SR, 0.7 * SR))}) nan ${r.nan}`); }
console.log('--- eco vs HQ CPU (8 notes, 4-voice unison both oscs)');
for (const eco of [false, true]) { const P = saw(); P.osc2.on = true; P.osc1.uni = { voices: 4, detune: 0.3, spread: 0.6, style: 'unison' }; P.osc2.uni = { voices: 4, detune: 0.3, spread: 0.6, style: 'unison' }; P.guard.eco = eco; P.play = { voices: 8 };
  const ev = []; [45, 48, 52, 55, 57, 60, 64, 67].forEach((nn, i) => ev.push(on(i * 0.02, nn))); const r = run('eco', P, 1.5, ev, [], true); console.log(`  ${eco ? 'eco' : 'HQ '} cpu ${r.cpu.toFixed(1)}% rms ${r.rms.toFixed(1)}`); }
console.log('--- status message carries snd (glow)');
{ const p = new ctx.ZorpProcessor(); let st = null; p.port = { postMessage: m => { if (m.type === 'status') st = m; } }; const P = saw(); P.osc1.uni = { voices: 3, style: 'power' }; p.onMsg({ type: 'params', params: P }); p.onMsg({ type: 'noteOn', note: 60, vel: 100 });
  const o = [new Float32Array(128), new Float32Array(128)]; for (let i = 0; i < 40; i++) p.process([], [o]); console.log('  snd', JSON.stringify(st && st.snd && st.snd.map(a => a.map(x => +x.toFixed(2))))); }
console.log('--- playhead driven by step seq / key / vel with sections (sample osc)');
{ const mk = (drive, extra) => { const P = baseParams(); P.osc1.on = true; P.osc1.mode = 'sample'; P.osc1.sample = 'pad_dm9'; Object.assign(P.osc1.ph, { drive, dlen: 0.1, dmode: 'pp' }, extra || {});
    P.mk = { lfo1: { kind: 'seq', seq: { steps: [0.1, 0.5, 0.8, 0.3], len: 4, rateMode: 'hz', rate: 4, mode: 'trigger' } } }; return P; };
  for (const [d, ex] of [['lfo1'], ['key'], ['vel'], ['key', { chips: [{ v: 40, pos: 0.2 }, { v: 50, pos: 0.7 }] }], ['env1', { drc: [[0, 1], [1, 0]] }]]) {
    const r = run('drv', mk(d, ex), 1, [on(0, 45, 90)], ['pad_dm9'], true); console.log(`  drive ${d.padEnd(5)} ${ex ? JSON.stringify(ex).slice(0, 40) : ''} rms ${r.rms.toFixed(1)} nan ${r.nan}`); } }
console.log('--- route response curve (inverted saw on osc level)');
{ const P = saw(); P.mods = [{ src: 'vel', path: 'osc1.level', amt: -0.9, min: 0, max: 1, curve: 'lin', rc: [[0, 1], [1, 0]] }];
  const a = run('rc1', P, 0.5, [on(0, 45, 127)], [], true), b = run('rc2', P, 0.5, [on(0, 45, 10)], [], true); console.log(`  vel127 ${a.rms.toFixed(1)} vel10 ${b.rms.toFixed(1)} (curve flips: loud hits get less cut)`); }
console.log('--- cross lanes on the Pure sample (carrier = pad, source = osc1 saw)');
for (const t of ['cross', 'vocode', 'max', 'mean', 'sum', 'diff', 'ileave', 'xmorph', 'ring', 'impose', 'cycles', 'fm', 'sync']) {
  const P = saw(); P.osc1.srcOnly = true; P.pure.on = true; P.pure.sample = 'pad_dm9'; P.pure.mode = 'glide'; P.pure.x = { on: true, type: t, a: 0.8, b: 0.5, src: 'osc1' };
  const r = run('px', P, 1, [on(0, 45)], ['pad_dm9'], true); console.log(`  ${t.padEnd(7)} rms ${r.rms.toFixed(1)} peak ${r.peak.toFixed(2)} nan ${r.nan} cpu ${r.cpu.toFixed(1)}%`);
}
{ const P = saw(); P.osc1.srcOnly = true; P.pure.on = true; P.pure.sample = 'pad_dm9'; const r = run('pref', P, 1, [on(0, 45)], ['pad_dm9'], true); console.log('  pure alone rms', r.rms.toFixed(1)); P.pure.srcOnly = true; console.log('  pure srcOnly rms', run('pso', P, 1, [on(0, 45)], ['pad_dm9'], true).rms.toFixed(1)); }
{ const P = saw(); P.pure.on = true; P.pure.sample = 'pad_dm9'; P.pure.srcOnly = true; P.osc1.x = { on: true, type: 'vocode', a: 0.8, b: 0.5, src: 'pure' }; console.log('  osc1 vocoded by srcOnly pure rms', run('pso2', P, 1, [on(0, 45)], ['pad_dm9'], true).rms.toFixed(1)); }
console.log('--- arp scale purity: seq [0,4,7] in C, played D (62) → stays on C/E/G');
{ const P = saw(); P.osc1.ph.offset = 0; P.mk = { lfo1: { kind: 'arp', arp: { steps: [0, 4, 7, null], len: 3, rateMode: 'hz', rate: 4, mode: 'trigger', pure: true } } };
  P.mods = [{ src: 'lfo1', path: 'osc1.semi', amt: 0.3, min: -24, max: 24, curve: 'lin' }];
  const p = new ctx.ZorpProcessor(); let st = null; p.port = { postMessage: m => { } }; p.onMsg({ type: 'params', params: P }); p.onMsg({ type: 'noteOn', note: 62, vel: 100 });
  const o = [new Float32Array(128), new Float32Array(128)], got = []; for (let b = 0; b < 344; b++) { p.process([], [o]); const v = p.voices.find(x => x.active); if (b % 43 === 5 && v) got.push(62 + v.vals.lfo1_st); } console.log('  notes', got.join(' ')); }
