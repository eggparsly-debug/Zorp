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
let P;
// 1. basic saw, chord
P = baseParams(); P.osc1.on = true; P.sub.on = true;
run('saw_chord', P, 3, [on(0, 48), on(0, 55), on(0, 60), on(0, 64), off(2, 48), off(2, 55), off(2, 60), off(2, 64)], []);
// 2. shape morph via playhead
P = baseParams(); P.osc1.on = true; P.osc1.ph = ph({ rateMode: 'hz', rate: 0.5, shape: 'tri' });
run('shape_morph', P, 4, [on(0, 45), off(3.5, 45)], []);
// 3. pure glide at 1x (should be transparent passthrough)
P = baseParams(); P.pure.on = true; P.pure.sample = 'sung_coventry';
run('pure_glide_1x', P, 9, [on(0, 60), off(8.5, 60)], ['sung_coventry']);
// 4. pure glide slow scroll 0.08x  (the Vital problem)
P = baseParams(); P.pure.on = true; P.pure.sample = 'sung_coventry'; P.pure.ph = ph({ rate: 0.08 });
run('pure_glide_slow', P, 8, [on(0, 60), off(7.5, 60)], ['sung_coventry']);
// 4b. freeze on a vowel
P = baseParams(); P.pure.on = true; P.pure.sample = 'sung_coventry'; P.pure.ph = ph({ rate: 0, offset: 0.12 });
run('pure_glide_freeze', P, 5, [on(0, 60), off(4.5, 60)], ['sung_coventry']);
// 5. spoken slow + drums slow (transients)
P = baseParams(); P.pure.on = true; P.pure.sample = 'spoken_schiller'; P.pure.ph = ph({ rate: 0.25 });
run('pure_spoken_quarter', P, 8, [on(0, 60), off(7.5, 60)], ['spoken_schiller']);
P = baseParams(); P.pure.on = true; P.pure.sample = 'drums_loop96'; P.pure.ph = ph({ rate: 0.3 });
run('pure_drums_slow', P, 8, [on(0, 60), off(7.5, 60)], ['drums_loop96']);
P = baseParams(); P.pure.on = true; P.pure.sample = 'ambient_birds'; P.pure.ph = ph({ rate: 0.1, mode: 'run' });
run('pure_birds_run', P, 6, [on(0, 60), off(5.5, 60)], ['ambient_birds']);
// 6. tape scratch with sine
P = baseParams(); P.pure.on = true; P.pure.sample = 'drums_loop96'; P.pure.mode = 'tape'; P.pure.ph = ph({ shape: 'sine', rate: 0.7, start: 0.2, end: 0.6 });
run('pure_tape_sine', P, 6, [on(0, 60), off(5.5, 60)], ['drums_loop96']);
P = baseParams(); P.pure.on = true; P.pure.sample = 'track_1925'; P.pure.mode = 'tape'; P.pure.ph = ph({ shape: 'rnd_step', rateMode: 'hz', rate: 4 });
run('pure_tape_rndstep', P, 5, [on(0, 60), off(4.5, 60)], ['track_1925']);
// 7. sample oscillator (harmonic resynthesis) playing a melody
P = baseParams(); P.osc1.on = true; P.osc1.mode = 'sample'; P.osc1.sample = 'sung_manger'; P.osc1.ph = ph({ rate: 0.5 });
run('osc_sample_melody', P, 6, [on(0, 57), off(1.4, 57), on(1.5, 60), off(2.9, 60), on(3, 64), off(4.4, 64), on(4.5, 45), off(5.8, 45)], ['sung_manger']);
P = baseParams(); P.osc1.on = true; P.osc1.mode = 'sample'; P.osc1.sample = 'drums_loop96'; P.osc1.ph = ph({ rate: 0.5 });
run('osc_sample_drums', P, 5, [on(0, 48), off(4.5, 48)], ['drums_loop96']);
// 8. stress: 8 voices sample osc x2 + per-voice pure
P = baseParams(); for (const o of ['osc1', 'osc2']) { P[o].on = true; P[o].mode = 'sample'; P[o].sample = 'sung_manger'; P[o].ph = ph({ rate: 0.4 }); }
P.pure.on = true; P.pure.sample = 'ambient_drone'; P.pure.ph = ph({ rate: 0.2 }); P.sub.on = true;
const ev = []; [48, 52, 55, 59, 62, 65, 69, 72].forEach((m, i) => ev.push(on(i * 0.05, m)));
run('stress_8voices', P, 3, ev, ['sung_manger', 'ambient_drone']);
// 9. hit & run
P = baseParams(); P.osc1.on = true; P.pure.on = true; P.pure.sample = 'drums_loop96'; P.pure.trig = 'hitrun'; P.pure.ph = ph({ mode: 'hitrun' }); P.env.r = 1.2;
run('hitrun', P, 4, [on(0, 60), off(1, 60)], ['drums_loop96']);

P = baseParams(); P.osc1.on = true; P.osc1.warp = 'sync'; P.osc1.warpAmt = 0.6;
run('warp_sync', P, 2, [on(0, 48), off(1.5, 48)], []);
for (const w of ['bend', 'squeeze', 'mirror', 'drive', 'fold', 'asym', 'rect', 'crush']) { P = baseParams(); P.osc1.on = true; P.osc1.warp = w; P.osc1.warpAmt = 0.7; run('warp_' + w, P, 1.5, [on(0, 45), on(0, 57), off(1.2, 45), off(1.2, 57)], []); }
for (const [w1, w2] of [['sync', 'fold'], ['bend', 'squeeze'], ['mirror', 'sync'], ['drive', 'crush'], ['squeeze', 'mirror']]) { P = baseParams(); P.osc1.on = true; P.osc1.ph.offset = 0.5; P.osc1.warp = w1; P.osc1.warpAmt = 0.6; P.osc1.warp2 = w2; P.osc1.warpAmt2 = 0.6; run(`warp2_${w1}_${w2}`, P, 1.5, [on(0, 45), on(0, 57), off(1.2, 45), off(1.2, 57)], []); }
P = baseParams(); P.osc1.on = true; P.osc1.mode = 'sample'; P.osc1.sample = 'sung_manger'; P.osc1.ph = ph({ rate: 0.5 }); P.osc1.warp = 'fold'; P.osc1.warpAmt = 0.5;
run('warp_fold_sample', P, 3, [on(0, 57), off(2.5, 57)], ['sung_manger']);
P = baseParams(); P.osc1.on = true; P.env = { dl: 0.1, a: 0.3, h: 0.2, d: 0.5, s: 0.4, r: 0.6, ac: 3, dc: -5, rc: -2 };
run('env_dahdsr', P, 2.5, [on(0, 60), off(1.5, 60)], []);
// modulation matrix
P = baseParams(); P.osc1.on = true; P.osc1.warp = 'fold';
P.lfo1 = Object.assign(ctx.zLfoPreset('Sine'), { rate: 3, rateMode: 'hz', sync: '1/4', offset: 0, mode: 'trigger', once: false });
P.env2 = { dl: 0, a: 0.4, h: 0, d: 0.6, s: 0.2, r: 0.3, ac: 0, dc: -4, rc: -4 };
P.macros = [{ v: 0.8 }, { v: 0 }, { v: 0 }, { v: 0 }];
P.mods = [
  { src: 'lfo1', path: 'osc1.level', amt: -0.6, bi: false, min: 0, max: 1, curve: 'lin' },
  { src: 'env2', path: 'osc1.warpAmt', amt: 0.9, bi: false, min: 0, max: 1, curve: 'lin' },
  { src: 'm1', path: 'osc1.ph.offset', amt: -0.4, bi: false, min: 0, max: 1, curve: 'lin' },
  { src: 'vel', path: 'osc1.semi', amt: 0.5, bi: true, min: -12, max: 12, curve: 'lin', step: 1 }];
P.osc1.warpAmt = 0;
const r = run('mods_matrix', P, 2.5, [on(0, 48, 127), off(2, 48)], []);
const seg = t => { let s = 0; const i0 = Math.floor(t * SR); for (let i = i0; i < i0 + 441; i++) s += r.L[i] * r.L[i]; return Math.sqrt(s / 441).toFixed(3); };
console.log('lfo-modulated level over 0.5s:', [0.5, 0.55, 0.6, 0.65, 0.7, 0.75, 0.8, 0.85].map(seg).join(' '));

// ---- filters ----
const SWEEP = { src: 'lfo1', path: 'f1.cutoff', amt: 0.6, bi: true, min: 20, max: 20000, curve: 'log' };
for (const ty of ['svf', 'ladder', 'diode', 'ms20']) for (const res of [0.3, 1]) {
  P = baseParams(); P.osc1.on = true; P.f1 = mkF({ on: true, type: ty, cutoff: 800, res, drive: 0.4 });
  P.lfo1 = Object.assign(ctx.zLfoPreset('Sine'), { rate: 0.7, rateMode: 'hz', sync: '1/4', offset: 0, mode: 'trigger', once: false }); P.mods = [SWEEP];
  run(`filt_${ty}_res${res}`, P, 2.5, [on(0, 36), on(0, 48), off(2.2, 36), off(2.2, 48)], []);
}
for (const m of [0.33, 0.66, 1]) { P = baseParams(); P.osc1.on = true; P.f1 = mkF({ on: true, type: 'svf', cutoff: 1200, res: 0.6, morph: m }); run('filt_svf_morph' + m, P, 1.2, [on(0, 48), off(1, 48)], []); }
for (const ty of ['odd', 'even', 'nth', 'comb', 'tilt', 'spread']) {
  P = baseParams(); P.osc1.on = true; P.f1 = mkF({ on: true, type: ty, res: 0.9, morph: 0.8, n: 3, ratio: 2, cutoff: 6000 }); run('filt_' + ty, P, 1.5, [on(0, 45), on(0, 52), off(1.2, 45), off(1.2, 52)], []);
}
for (const [vf, vo] of [[0, 0], [1, 0], [0, 1], [1, 1], [0.5, 0.5]]) { P = baseParams(); P.osc1.on = true; P.f1 = mkF({ on: true, type: 'formant', vf, vo }); run(`filt_formant_${vf}_${vo}`, P, 1.2, [on(0, 48), off(1, 48)], []); }
P = baseParams(); P.osc1.on = true; P.f1 = mkF({ on: true, type: 'formant', vf: 0.2, vo: 0.3 }); run('filt_formant_high', P, 1.2, [on(0, 84), off(1, 84)], []);
// series + parallel routing, 8 voices
P = baseParams(); P.osc1.on = true; P.osc2.on = true; P.sub.on = true;
P.f1 = mkF({ on: true, type: 'ladder', cutoff: 1500, res: 0.5, in: { osc1: true, osc2: false, pure: false, sub: false } });
P.f2 = mkF({ on: true, type: 'formant', prev: true, in: { osc1: false, osc2: false, pure: false, sub: false } });
P.f3 = mkF({ on: true, type: 'comb', res: 0.85, in: { osc1: false, osc2: true, pure: false, sub: false } });
P.f4 = mkF({ on: true, type: 'svf', cutoff: 3000, prev: true, in: { osc1: false, osc2: false, pure: false, sub: false } });
const ev2 = []; [48, 52, 55, 59, 62, 65, 69, 72].forEach((m, i) => ev2.push(on(i * 0.05, m))); run('filt_routing_8v', P, 2.5, ev2, []);
P = baseParams(); P.pure.on = true; P.pure.sample = 'sung_coventry'; P.pure.ph = ph({ rate: 0.2, mode: 'run' }); P.f1 = mkF({ on: true, type: 'svf', cutoff: 900, res: 0.7 });
run('filt_global_pure', P, 3, [on(0, 60), off(2.6, 60)], ['sung_coventry']);
// reverse point + pitch bend scale jump + mod-wheel playhead
P = baseParams(); P.osc1.on = true;
P.lfo1 = Object.assign(ctx.zLfoPreset('Saw up'), { rate: 1, rateMode: 'hz', sync: '1/4', offset: 0, mode: 'trigger', once: false });
P.mods = [{ src: 'lfo1', path: 'osc1.level', amt: -0.9, bi: false, rev: true, rp: 0.5, re: 0, min: 0, max: 1, curve: 'lin' }];
const rr = run('mod_reverse', P, 1.2, [on(0, 48), off(1.1, 48)], []);
const seg2 = t => { let s = 0; const i0 = Math.floor(t * SR); for (let i = i0; i < i0 + 441; i++) s += rr.L[i] * rr.L[i]; return Math.sqrt(s / 441).toFixed(3); };
console.log('reverse (level dips mid-cycle, back at end):', [0.05, 0.3, 0.5, 0.7, 0.95].map(seg2).join(' '));
{ const p = new ctx.ZorpProcessor(); const Q = baseParams(); Q.osc1.on = true; Q.pbRange = 2; Q.pbScale = true; Q.scale = { on: true, root: 0, steps: [1,0,1,0,1,1,0,1,0,1,0,1] }; p.onMsg({ type: 'params', params: Q }); p.onMsg({ type: 'pb', v: 1 }); p.onMsg({ type: 'noteOn', note: 64, vel: 100 }); const o = new Float32Array(128); for (let i = 0; i < 400; i++) p.process([], [[o, new Float32Array(128)]]); console.log('pb scale jump ok, no throw'); }
P = baseParams(); P.pure.on = true; P.pure.sample = 'sung_coventry'; P.pure.ph = ph({ drive: 'mw' });
run('pure_driven_by_mw', P, 2, [on(0, 60), { t: 0.5, m: { type: 'mw', v: 0.3 } }, { t: 1.0, m: { type: 'mw', v: 0.31 } }, off(1.9, 60)], ['sung_coventry']);
// playstyle: legato glide + compressor
function pitchTrack(r, t0, t1) { const out = []; for (let t = t0; t < t1; t += 0.1) { const i0 = Math.floor(t * SR), N = 4096; let zc = 0; for (let i = i0 + 1; i < i0 + N; i++) if (r.L[i - 1] <= 0 && r.L[i] > 0) zc++; out.push(Math.round(zc * SR / N)); } return out.join(' '); }
P = baseParams(); P.osc1.on = true; P.osc1.ph.offset = 0; P.play = { voices: 1, mode: 'legato', glide: 0.4, slope: 0.5, glideMode: 'always', velAmp: 0.3, prio: 'last' };
let r2 = run('play_legato', P, 2.2, [on(0, 57), on(0.6, 69), off(1.3, 69), off(2.0, 57)], []);
console.log('legato pitch (Hz, glides 220→440 then back):', pitchTrack(r2, 0.2, 2.0));
P.play.mode = 'poly'; P.play.voices = 2; P.play.glide = 0;
run('play_poly2', P, 1.2, [on(0, 48), on(0.1, 52), on(0.2, 55), off(1, 48), off(1, 52), off(1, 55)], []);
P = baseParams(); P.osc1.on = true; P.osc2.on = true; P.sub.on = true;
P.comp = { on: true, mix: 1, att: 0.01, rel: 0.15, g1: 1, g2: 1, g3: 1, th1: -24, rh1: 0.8, tl1: -50, rl1: 0.3, th2: -24, rh2: 0.8, tl2: -50, rl2: 0.3, th3: -24, rh3: 0.8, tl3: -50, rl3: 0.3 };
run('comp_on', P, 1.5, [on(0, 45, 127), on(0, 52, 127), off(1.2, 45), off(1.2, 52)], []);
P.comp.on = false; run('comp_off', P, 1.5, [on(0, 45, 127), on(0, 52, 127), off(1.2, 45), off(1.2, 52)], []);

// ---- distortion chain + space FX ----
const fxBase = () => ({ xpre: { on: false, tight: 0.4, push: 0.3, pushF: 900, in: { osc1: true, osc2: true, pure: true } }, xcyc: { on: false, proc: 'repeat', n: 2, chaos: 0, mix: 1 }, xdrv: { on: false, char: 'overdrive', drive: 0.6, stages: 2, vel: 0.3, gate: -90, level: 0 }, xtone: { on: false, bass: 0, mid: 0, midF: 800, treble: 0 }, xcab: { on: false, type: '4x12', mic: 0 }, xblend: { on: false, blend: 0, glue: 0, out: 0 }, xdly: { on: false, time: 0.3, sync: false, div: '1/4', dotted: false, fb: 0.4, ping: true, tone: 6000, mix: 0.3 }, xrev: { on: false, mode: 'reverb', size: 0.6, decay: 0.6, damp: 0.4, pre: 0.02, width: 1, mix: 0.25, rate: 0.6, depth: 0.5 }, xflg: { on: false, mode: 'flanger', rate: 0.3, depth: 0.6, delay: 0.3, fb: 0.7, mix: 0.5, stages: 6, center: 800 }, fxOrder: 'fx' });
for (const ch of ['metal', 'overdrive', 'fuzz', 'bass', 'tape', 'destroy']) {
  P = Object.assign(baseParams(), fxBase()); P.osc1.on = true; Object.assign(P.xpre, { on: true }); Object.assign(P.xdrv, { on: true, char: ch, drive: 0.8, stages: 3 }); P.xtone.on = true; P.xcab.on = true;
  run('dist_' + ch, P, 1.5, [on(0, 40), on(0, 47), on(0, 52), off(1.2, 40), off(1.2, 47), off(1.2, 52)], []);
}
for (const pr of ['multiply', 'divide', 'harmonic', 'telescope', 'repeat', 'omit', 'shuffle', 'fractal']) {
  P = Object.assign(baseParams(), fxBase()); P.osc1.on = true; P.osc1.mode = 'sample'; P.osc1.sample = 'sung_manger'; P.osc1.ph = ph({ rate: 0.4 }); Object.assign(P.xcyc, { on: true, proc: pr, n: 3, chaos: pr === 'shuffle' ? 0.4 : 0 });
  run('cyc_' + pr, P, 1.5, [on(0, 52), off(1.3, 52)], ['sung_manger']);
}
P = Object.assign(baseParams(), fxBase()); P.osc1.on = true; P.sub.on = true; P.f1 = mkF({ on: true, type: 'ladder', cutoff: 900, res: 0.5 }); Object.assign(P.xdrv, { on: true, char: 'metal', drive: 0.9 }); P.xcab.on = true; P.fxOrder = 'filt';
run('order_filt_first', P, 1.5, [on(0, 40), off(1.2, 40)], []);
P.fxOrder = 'fx'; run('order_fx_first', P, 1.5, [on(0, 40), off(1.2, 40)], []);
P = Object.assign(baseParams(), fxBase()); P.osc1.on = true; P.env.r = 0.1; P.xdly.on = true; P.xrev.on = true; P.xflg.on = true;
run('space_all', P, 3, [on(0, 60), off(0.3, 60), on(1, 64), off(1.3, 64)], []);
P.xrev.mode = 'chorus'; P.xflg.mode = 'phaser'; run('space_chorus_phaser', P, 2, [on(0, 60), off(1.5, 60)], []);
P = Object.assign(baseParams(), fxBase()); for (const o of ['osc1', 'osc2']) { P[o].on = true; } P.sub.on = true; P.xpre.on = true; P.xcyc.on = true; Object.assign(P.xdrv, { on: true, char: 'metal', stages: 3 }); P.xtone.on = true; P.xcab.on = true; P.xblend.on = true; P.xdly.on = true; P.xrev.on = true;
const evx = []; [40, 47, 52, 55, 59, 64].forEach((m, i) => evx.push(on(i * 0.03, m))); run('fx_stress_6v', P, 2, evx, []);
