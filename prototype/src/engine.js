/* ============================================================
   ZORP engine — shared by the main thread (analysis, shape math)
   and the AudioWorklet (all DSP). Plain script, no imports.
   ============================================================ */
var Z = { N: 2048, H: 512, B: 1025, TBL: 2048, NB: 48, KMAX: 400 };
var TWO_PI = Math.PI * 2;
var ZSR = (typeof sampleRate !== 'undefined') ? sampleRate : 44100;
var ZNOW = (typeof performance !== 'undefined' && performance.now) ? () => performance.now() : () => Date.now();

/* ---------- radix-2 complex FFT ---------- */
class ZFFT {
  constructor(n) {
    this.n = n; const bits = Math.round(Math.log2(n));
    this.cos = new Float32Array(n / 2); this.sin = new Float32Array(n / 2);
    for (let i = 0; i < n / 2; i++) { this.cos[i] = Math.cos(TWO_PI * i / n); this.sin[i] = Math.sin(TWO_PI * i / n); }
    this.rev = new Uint32Array(n);
    for (let i = 0; i < n; i++) { let r = 0, x = i; for (let b = 0; b < bits; b++) { r = (r << 1) | (x & 1); x >>= 1; } this.rev[i] = r; }
  }
  transform(re, im, inv) {
    const n = this.n, rev = this.rev, C = this.cos, S = this.sin;
    for (let i = 0; i < n; i++) { const j = rev[i]; if (j > i) { let t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; } }
    for (let size = 2; size <= n; size <<= 1) {
      const half = size >> 1, step = n / size;
      for (let i = 0; i < n; i += size) {
        for (let j = i, k = 0; j < i + half; j++, k += step) {
          const c = C[k], s = inv ? S[k] : -S[k], l = j + half;
          const tr = re[l] * c - im[l] * s, ti = re[l] * s + im[l] * c;
          re[l] = re[j] - tr; im[l] = im[j] - ti; re[j] += tr; im[j] += ti;
        }
      }
    }
    if (inv) { const g = 1 / n; for (let i = 0; i < n; i++) { re[i] *= g; im[i] *= g; } }
  }
}
function zHann(n) { const w = new Float32Array(n); for (let i = 0; i < n; i++) w[i] = 0.5 - 0.5 * Math.cos(TWO_PI * i / n); return w; }
function zPrinc(x) { return x - TWO_PI * Math.round(x / TWO_PI); }
function zHash(n) { let x = (Math.imul(n | 0, 374761393) + 668265263) | 0; x = Math.imul(x ^ (x >>> 13), 1274126177); x ^= x >>> 16; return (x >>> 0) / 4294967296; }
function zFrac(x) { return x - Math.floor(x); }
// fast sine table (4096 pts, linear interp) for the per-bin resynthesis loops
var ZT = (function () { const n = 4096, t = new Float32Array(n + 1); for (let i = 0; i <= n; i++) t[i] = Math.sin(TWO_PI * i / n); return t; })();
var ZTK = 4096 / TWO_PI, ZQ = Math.PI / 2;
function zSin(x) { const f = x * ZTK, i = Math.floor(f), t = f - i, j = i & 4095; return ZT[j] + (ZT[j + 1] - ZT[j]) * t; }
function zCos(x) { return zSin(x + ZQ); }

/* ---------- sample analysis (main thread) ----------
   STFT N=2048 hop=512. Per frame: per-channel magnitudes, mid phase, L/R phase offsets,
   instantaneous frequency, tonal peak regions (for phase locking), a harmonic envelope
   (for the pitched oscillators), noise band envelope, f0 estimate, transient onsets.   */
function zorpAnalyze(L, R, sr, onProgress, sens) {
  const onThr = 0.33 * Math.pow(2, (0.5 - (sens ?? 0.5)) * 2);
  const { N, H, B, NB } = Z;
  const mono = (R === L) || !R;
  if (!R) R = L;
  const len = L.length, F = Math.ceil(len / H) + 2;
  const fft = new ZFFT(N), win = zHann(N);
  const FB = F * B;
  const magL = new Float32Array(FB), magR = mono ? magL : new Float32Array(FB);
  const phM = new Float32Array(FB), omega = new Float32Array(FB), envT = new Float32Array(FB);
  const dL = mono ? null : new Float32Array(FB), dR = mono ? null : new Float32Array(FB);
  const region = new Int16Array(FB);
  const envN = new Float32Array(F * NB), f0 = new Float32Array(F), energy = new Float32Array(F), flux = new Float32Array(F);
  const re = new Float32Array(N), im = new Float32Array(N);
  const mavg = new Float32Array(B), prevM = new Float32Array(B), prevPh = new Float32Array(B), pre = new Float64Array(B + 1);
  const binHz = sr / N;
  const bandEdge = new Int32Array(NB + 1);
  for (let i = 0; i <= NB; i++) bandEdge[i] = Math.min(B - 1, Math.max(1, Math.round(30 * Math.pow((sr / 2) / 30, i / NB) / binHz)));
  const bandCenter = new Float32Array(NB);
  for (let b = 0; b < NB; b++) bandCenter[b] = 0.5 * (bandEdge[b] + bandEdge[b + 1]);
  // float band index for every bin (for noise resynthesis)
  const bandPos = new Float32Array(B);
  for (let k = 0; k < B; k++) {
    if (k <= bandCenter[0]) bandPos[k] = 0; else if (k >= bandCenter[NB - 1]) bandPos[k] = NB - 1;
    else { let b = 0; while (b < NB - 2 && bandCenter[b + 1] < k) b++; bandPos[k] = b + (k - bandCenter[b]) / Math.max(1e-6, bandCenter[b + 1] - bandCenter[b]); }
  }
  const peaks = new Int32Array(B);
  let lastF0 = 200;
  for (let f = 0; f < F; f++) {
    const c = f * H, s0 = c - N / 2, o = f * B;
    for (let n = 0; n < N; n++) { const idx = s0 + n; const ok = idx >= 0 && idx < len; re[n] = ok ? L[idx] * win[n] : 0; im[n] = ok ? R[idx] * win[n] : 0; }
    fft.transform(re, im, false);
    let fmax = 0, e = 0;
    for (let k = 0; k < B; k++) {
      const kN = (N - k) % N;
      const zr = re[k], zi = im[k], br = re[kN], bi = -im[kN];
      const xlr = (zr + br) * 0.5, xli = (zi + bi) * 0.5;
      const xrr = (zi - bi) * 0.5, xri = -(zr - br) * 0.5;
      let ml, mr, pm;
      if (mono) { ml = Math.hypot(xlr, xli); mr = ml; pm = Math.atan2(xli, xlr); magL[o + k] = ml; }
      else {
        ml = Math.hypot(xlr, xli); mr = Math.hypot(xrr, xri); magL[o + k] = ml; magR[o + k] = mr;
        pm = Math.atan2(xli + xri, xlr + xrr);
        dL[o + k] = zPrinc(Math.atan2(xli, xlr) - pm); dR[o + k] = zPrinc(Math.atan2(xri, xrr) - pm);
      }
      phM[o + k] = pm;
      const bc = TWO_PI * k / N;
      omega[o + k] = f === 0 ? bc : bc + zPrinc(pm - prevPh[k] - bc * H) / H;
      prevPh[k] = pm;
      const m = mono ? ml : 0.5 * (ml + mr); mavg[k] = m; if (m > fmax) fmax = m; e += m * m;
    }
    energy[f] = e;
    // relative spectral flux (HFC-weighted) for transients
    let fl = 0, tot = 0;
    for (let k = 1; k < B; k++) { const w = Math.sqrt(k); const d = mavg[k] - prevM[k]; if (d > 0) fl += d * w; tot += mavg[k] * w; prevM[k] = mavg[k]; }
    flux[f] = fl / (tot + 1e-9);
    // local mean for peak picking
    pre[0] = 0; for (let k = 0; k < B; k++) pre[k + 1] = pre[k] + mavg[k];
    let np = 0; const floorAbs = Math.max(fmax * 0.0032, 1e-6 * N);
    for (let k = 2; k < B - 2; k++) {
      const m = mavg[k];
      if (m > mavg[k - 1] && m >= mavg[k + 1] && m > mavg[k - 2] && m >= mavg[k + 2] && m > floorAbs) {
        const a = Math.max(0, k - 16), b = Math.min(B, k + 17);
        const mean = (pre[b] - pre[a]) / (b - a);
        const dev = Math.abs(omega[o + k] - TWO_PI * k / N) * N / TWO_PI;
        if (m > 2.0 * mean && dev <= 1.0) peaks[np++] = k;
      }
    }
    for (let k = 0; k < B; k++) region[o + k] = -1;
    for (let i = 0; i < np; i++) {
      const p = peaks[i];
      let lb = i > 0 ? ((peaks[i - 1] + p) >> 1) + 1 : p - 3; lb = Math.max(lb, p - 3, 0);
      let rb = i < np - 1 ? ((p + peaks[i + 1]) >> 1) : p + 3; rb = Math.min(rb, p + 3, B - 1);
      for (let k = lb; k <= rb; k++) region[o + k] = p;
    }
    // harmonic envelope (sinusoid amplitude units: |X|*4/N)
    if (np === 0) { for (let k = 0; k < B; k++) envT[o + k] = 0; }
    else {
      const amp = (p) => Math.max(1e-9, mavg[p] * 4 / N);
      const p0 = peaks[0], a0 = amp(p0);
      for (let k = 0; k < p0; k++) { const r = k / p0; envT[o + k] = a0 * r * r; }
      for (let i = 0; i < np - 1; i++) {
        const pa = peaks[i], pb = peaks[i + 1], la = Math.log(amp(pa)), lb2 = Math.log(amp(pb));
        for (let k = pa; k < pb; k++) envT[o + k] = Math.exp(la + (lb2 - la) * (k - pa) / (pb - pa));
      }
      const pl = peaks[np - 1], al = amp(pl);
      for (let k = pl; k < B; k++) { const r = pl / Math.max(k, 1); envT[o + k] = al * r * r * r * r; }
    }
    // f0 estimate from peak spacing below 2 kHz
    let est = 0;
    if (np >= 2) {
      const diffs = [];
      for (let i = 1; i < np && peaks[i] * binHz < 2000; i++) diffs.push(peaks[i] - peaks[i - 1]);
      if (diffs.length) { diffs.sort((a, b) => a - b); est = diffs[diffs.length >> 1] * binHz; }
    }
    if (!est && np >= 1) est = peaks[0] * binHz;
    if (est) lastF0 = Math.min(1000, Math.max(50, est));
    f0[f] = lastF0;
    // noise bands from non-tonal bins
    for (let b = 0; b < NB; b++) {
      let s = 0, cnt = 0, mn = 1e30;
      for (let k = bandEdge[b]; k <= bandEdge[b + 1]; k++) { const m = mavg[k]; if (m < mn) mn = m; if (region[o + k] < 0) { s += m * m; cnt++; } }
      envN[f * NB + b] = cnt ? Math.sqrt(s / cnt) : mn * 0.5;
    }
    if (onProgress && (f & 127) === 0) onProgress(f / F);
  }
  // transient onsets
  let maxE = 0; for (let f = 0; f < F; f++) if (energy[f] > maxE) maxE = energy[f];
  const onsets = []; let lastOn = -99;
  for (let f = 2; f < F - 2; f++) {
    const fl = flux[f];
    if (fl > onThr && fl >= flux[f - 1] && fl > flux[f + 1] && energy[f] > maxE * 1e-4 && energy[f] > energy[f - 2] * 1.4 && f - lastOn >= 4) {
      // refine to the 64-sample block with the biggest energy rise
      const c = f * H; let best = c - H, bestRise = -1, prevE = -1;
      for (let s = c - N / 2; s < c + H / 2; s += 64) {
        let be = 0; for (let i = s; i < s + 64; i++) { if (i >= 0 && i < len) { const v = L[i] + R[i]; be += v * v; } }
        if (prevE >= 0 && be - prevE > bestRise) { bestRise = be - prevE; best = s; }
        prevE = be;
      }
      onsets.push(Math.max(0, best)); lastOn = f;
    }
  }
  return {
    mono, sr, len, F, L, R: mono ? L : R, magL, magR, phM, dL, dR, omega, region, envT, envN, f0,
    bandPos, onsets: Float64Array.from(onsets), lowBin: Math.ceil(150 / binHz)
  };
}
function zTransferList(a) {
  const s = new Set([a.L.buffer, a.R.buffer, a.magL.buffer, a.magR.buffer, a.phM.buffer, a.omega.buffer, a.region.buffer, a.envT.buffer, a.envN.buffer, a.f0.buffer, a.bandPos.buffer, a.onsets.buffer]);
  if (a.dL) { s.add(a.dL.buffer); s.add(a.dR.buffer); }
  return [...s];
}
// transient zones: when playing slowly, the spectral readers skip [onset-H, onset+2H)
function zRemap(s, pos) {
  const on = s.onsets, H = Z.H; if (!on.length) return pos;
  let lo = 0, hi = on.length - 1, idx = -1;
  while (lo <= hi) { const m = (lo + hi) >> 1; if (on[m] <= pos + H) { idx = m; lo = m + 1; } else hi = m - 1; }
  if (idx < 0) return pos;
  const os = on[idx];
  return (pos >= os - H && pos < os + 2 * H) ? os + 2 * H : pos;
}

/* ---------- shape cards ----------
   The oscillator's shape line is a row of cards the playhead scrolls through (0 = first card, 1 = last).
   Each card is a harmonic spectrum (magnitude + phase, harmonics 1..ZCARD_K). Built-in cards are below;
   saved / baked cards live in ZCARD_USER (sent to the audio thread with a 'cards' message). */
var ZCARD_K = 400;
var ZCARD_LIST = [
  ['sine', 'SIN', 'Sine'], ['tri', 'TRI', 'Triangle'], ['saw', 'SAW', 'Saw'], ['square', 'SQR', 'Square'], ['pulse', 'PLS', 'Narrow pulse'],
  ['halfsine', 'HSIN', 'Half-sine'], ['parabola', 'PARA', 'Parabola'], ['trap', 'TRAP', 'Trapezoid'], ['stairs', 'STEP', 'Staircase'],
  ['buzz', 'BUZZ', 'Buzz'], ['dsaw', '2SAW', 'Double saw'], ['organ', 'ORGN', 'Organ'], ['hollow', 'HOLW', 'Hollow'], ['vocal', 'VOX', 'Vocal pulse']
];
var ZLINE_DEF = { cards: ['sine', 'tri', 'saw', 'square', 'pulse'], gaps: ['spectral', 'spectral', 'spectral', 'spectral'] };
var ZCARD_USER = {};
var ZLOGK = (function () { const t = new Float32Array(514); for (let k = 1; k < 514; k++) t[k] = Math.log(k); return t; })();
function zCardFromCx(name, cr, ci, extra) {   // complex (cos-form) -> card with magnitude / phase too
  const K = ZCARD_K, m = new Float32Array(K + 1), p = new Float32Array(K + 1), r = new Float32Array(K + 1), i2 = new Float32Array(K + 1), ux = new Float32Array(K + 1), uy = new Float32Array(K + 1);
  for (let k = 1; k <= K; k++) { r[k] = cr[k] || 0; i2[k] = ci[k] || 0; m[k] = Math.hypot(r[k], i2[k]); p[k] = Math.atan2(i2[k], r[k]); ux[k] = Math.cos(p[k]); uy[k] = Math.sin(p[k]); }
  return Object.assign({ name, cr: r, ci: i2, m, p, ux, uy }, extra || {});
}
function zPulseCx(d, K, cr, ci) { for (let k = 1; k <= K; k++) { const th = TWO_PI * k * d, mm = 2 * Math.PI * k; cr[k] = 4 * Math.sin(th) / mm; ci[k] = -4 * (1 - Math.cos(th)) / mm; } }
var ZCARDS = (function () {
  const K = ZCARD_K, M = 8192, fft = new ZFFT(M), out = {};
  const tri = t => t < 0.25 ? 4 * t : t < 0.75 ? 2 - 4 * t : 4 * t - 4, saw = t => t < 0.5 ? 2 * t : 2 * t - 2;
  const fromFn = fn => { const re = new Float32Array(M), im = new Float32Array(M); for (let n = 0; n < M; n++) re[n] = fn(n / M); fft.transform(re, im, false); const cr = new Float32Array(K + 1), ci = new Float32Array(K + 1); for (let k = 1; k <= K; k++) { cr[k] = 2 * re[k] / M; ci[k] = 2 * im[k] / M; } return [cr, ci]; };
  const fromMag = f => { const cr = new Float32Array(K + 1), ci = new Float32Array(K + 1); for (let k = 1; k <= K; k++) { const a = f(k); cr[k] = 0; ci[k] = -a; } return [cr, ci]; };   // all-sine phase
  const fns = {
    sine: () => fromFn(t => Math.sin(TWO_PI * t)), tri: () => fromFn(tri), saw: () => fromFn(saw), square: () => fromFn(t => t < 0.5 ? 1 : -1),
    halfsine: () => fromFn(t => Math.max(0, Math.sin(TWO_PI * t)) * 2 - 0.6366),
    parabola: () => fromFn(t => t < 0.5 ? 16 * t * (0.5 - t) : -16 * (t - 0.5) * (1 - t)),
    trap: () => fromFn(t => Math.max(-1, Math.min(1, tri(t) * 2))),
    stairs: () => fromFn(t => (Math.floor(t * 5) / 4) * 2 - 1),
    // buzz: a thin impulse-train sound; low harmonics in phase, the rest spread (Schroeder) so it doesn't become one huge click
    buzz: () => { const cr = new Float32Array(K + 1), ci = new Float32Array(K + 1); for (let k = 1; k <= K; k++) { const a = Math.pow(k, -0.5), ph = k <= 6 ? 0 : Math.PI * (k - 6) * (k - 6) / 90; cr[k] = a * Math.cos(ph); ci[k] = a * Math.sin(ph); } return [cr, ci]; },
    dsaw: () => fromFn(t => saw(t) + 0.6 * saw((2 * t) % 1)),
    organ: () => fromMag(k => ({ 1: 1, 2: 0.8, 3: 0.6, 4: 0.5, 5: 0.25, 6: 0.18, 8: 0.35 })[k] || 0),
    hollow: () => fromMag(k => k % 2 ? Math.pow(k, -1.5) : 0),
    vocal: () => fromMag(k => (1 / k) * (0.4 + 2.2 * Math.exp(-(((k - 7) / 2.5) ** 2)) + 1.2 * Math.exp(-(((k - 16) / 4) ** 2))))
  };
  const names = {}; for (const [id, , nm] of ZCARD_LIST) names[id] = nm;
  for (const id in fns) { const [cr, ci] = fns[id](); out[id] = zCardFromCx(names[id], cr, ci, id === 'square' ? { duty: 0.5 } : null); }
  { const cr = new Float32Array(K + 1), ci = new Float32Array(K + 1); zPulseCx(0.08, K, cr, ci); out.pulse = zCardFromCx('Narrow pulse', cr, ci, { duty: 0.08 }); }
  return out;
})();
function zCard(id) { return ZCARDS[id] || ZCARD_USER[id] || ZCARDS.sine; }
function zCardRegister(id, name, m, p) {   // a saved / baked card (magnitude + phase arrays)
  const K = ZCARD_K, cr = new Float32Array(K + 1), ci = new Float32Array(K + 1);
  for (let k = 1; k <= K; k++) { const a = m[k] || 0, ph = p[k] || 0; cr[k] = a * Math.cos(ph); ci[k] = a * Math.sin(ph); }
  ZCARD_USER[id] = zCardFromCx(name, cr, ci);
}
// fast cos / sin of a phase in radians, from the shared sine table
function zSinR(ph) { return ZT[Math.round(ph * 651.8986469) & 4095]; }
function zCosR(ph) { return ZT[(Math.round(ph * 651.8986469) + 1024) & 4095]; }
// fills cr/ci (cos-form complex amplitudes, 1..K) for a position along the shape line.
// transitions per gap: blend (straight crossfade) · spectral (magnitude + phase separately: no dips; pulse→pulse = true PWM) · wipe (highs change first) · step
function zShapeCoefs(pos, K, cr, ci, line) {
  const L = line && line.cards && line.cards.length ? line : ZLINE_DEF, cs = L.cards, n = cs.length, KK = Math.min(K, ZCARD_K);
  for (let k = KK + 1; k <= K; k++) { cr[k] = 0; ci[k] = 0; }
  pos = Math.min(1, Math.max(0, pos || 0));
  const copy = C => { for (let k = 1; k <= KK; k++) { cr[k] = C.cr[k]; ci[k] = C.ci[k]; } };
  if (n === 1) return copy(zCard(cs[0]));
  const x = pos * (n - 1), i = Math.min(n - 2, Math.floor(x)), t = x - i, A = zCard(cs[i]), B = zCard(cs[i + 1]), tr = (L.gaps && L.gaps[i]) || 'spectral';
  if (t < 1e-6) return copy(A); if (t > 1 - 1e-6) return copy(B);
  if (tr === 'step') return copy(t < 0.5 ? A : B);
  if (tr === 'spectral' && A.duty && B.duty) return zPulseCx(A.duty + (B.duty - A.duty) * t, KK, cr, ci);
  if (tr === 'blend') { for (let k = 1; k <= KK; k++) { cr[k] = A.cr[k] + (B.cr[k] - A.cr[k]) * t; ci[k] = A.ci[k] + (B.ci[k] - A.ci[k]) * t; } return; }
  // magnitude lerp + phase-direction lerp (normalised): no trig per harmonic, no cancellation dips
  const lk = 1 / Math.log(KK + 1), wipe = tr === 'wipe', Am = A.m, Bm = B.m, Ax = A.ux, Ay = A.uy, Bx = B.ux, By = B.uy;
  for (let k = 1; k <= KK; k++) {
    let w = t; if (wipe) { const r = ZLOGK[k] * lk, q = (t - (1 - r) * 0.65) / 0.35; w = q < 0 ? 0 : q > 1 ? 1 : q; }
    const ma = Am[k], mb = Bm[k], m = ma + (mb - ma) * w;
    let ux, uy;
    if (ma < 1e-7) { ux = Bx[k]; uy = By[k]; } else if (mb < 1e-7) { ux = Ax[k]; uy = Ay[k]; }
    else { ux = Ax[k] + (Bx[k] - Ax[k]) * w; uy = Ay[k] + (By[k] - Ay[k]) * w; const l2 = ux * ux + uy * uy; if (l2 < 1e-6) { ux = -Ay[k]; uy = Ax[k]; } else { const il = 1 / Math.sqrt(l2); ux *= il; uy *= il; } }
    cr[k] = m * ux; ci[k] = m * uy;
  }
}
// spectral warps run on the harmonic table before the phase warps and shapers. Power is kept, the fundamental never disappears.
var ZSPECW = { tilt: 1, oddeven: 1, formant: 1, smear: 1, stretch: 1, comb: 1, disperse: 1 };
var ZSW_A = new Float32Array(512), ZSW_B = new Float32Array(512), ZSW_C = new Float32Array(512);
function zSpecWarp(t, a, cr, ci, K) {
  if (!ZSPECW[t] || !(a >= 0)) return;
  let p0 = 0; for (let k = 1; k <= K; k++) p0 += cr[k] * cr[k] + ci[k] * ci[k];
  if (p0 < 1e-20) return;
  if (t === 'tilt') { const e = (a - 0.5) * 2.6; if (Math.abs(e) < 1e-3) return; for (let k = 2; k <= K; k++) { const g = Math.pow(e > 0 ? Math.min(k, 48) : k, e); cr[k] *= g; ci[k] *= g; } }   // 50% = flat
  else if (t === 'oddeven') { const b = (a - 0.5) * 2; for (let k = 2; k <= K; k++) { const g = k & 1 ? (b > 0 ? 1 - b : 1) : (b < 0 ? 1 + b : 1); cr[k] *= g; ci[k] *= g; } }   // 50% = as is
  else if (t === 'comb') { const dep = Math.min(1, a * 2.5), P = 2 + a * 5; for (let k = 2; k <= K; k++) { const g = 1 - dep * (0.5 + 0.5 * Math.cos(TWO_PI * (k - 1) / P)); cr[k] *= g; ci[k] *= g; } }
  else if (t === 'disperse') { for (let k = 2; k <= K; k++) { const th = a * 6 * Math.PI * ((k - 1) / 40) ** 2, c = zCosR(th), sn = zSinR(th), r = cr[k] * c - ci[k] * sn; ci[k] = cr[k] * sn + ci[k] * c; cr[k] = r; } }
  else if (t === 'formant' || t === 'smear') {
    const M = ZSW_A, N = ZSW_B; for (let k = 1; k <= K; k++) M[k] = Math.hypot(cr[k], ci[k]);
    if (t === 'formant') { const ff = Math.pow(2, (a - 0.5) * 3); for (let k = 1; k <= K; k++) { const x = k / ff; if (x <= 1) N[k] = M[1]; else { const i = Math.floor(x), f = x - i; N[k] = i >= K ? 0 : M[i] + (M[i + 1] - M[i]) * f; } } }   // 50% = none
    else { const sg = a * 5 + 1e-3, R = Math.ceil(sg * 3); for (let k = 1; k <= K; k++) { let sm = 0, ws = 0; for (let j = Math.max(1, k - R); j <= Math.min(K, k + R); j++) { const w = Math.exp(-(((j - k) / sg) ** 2) / 2); sm += M[j] * w; ws += w; } N[k] = sm / ws; } }
    for (let k = 1; k <= K; k++) { if (M[k] > 1e-9) { const g = N[k] / M[k]; cr[k] *= g; ci[k] *= g; } else { cr[k] = 0; ci[k] = -N[k]; } }
    if (t === 'smear') for (let k = 2; k <= K; k++) { const th = a * Math.PI * (zHash(k * 7.13) * 2 - 1), c = zCosR(th), sn = zSinR(th), r = cr[k] * c - ci[k] * sn; ci[k] = cr[k] * sn + ci[k] * c; cr[k] = r; }
  } else if (t === 'stretch') {   // moves each harmonic's energy up to k^(1 + a·0.6): metallic, bell-ish (stays periodic)
    const R = ZSW_A, I = ZSW_B; R.fill(0, 0, K + 2); I.fill(0, 0, K + 2); R[1] = cr[1]; I[1] = ci[1];
    const e = 1 + a * 0.6; for (let k = 2; k <= K; k++) { const j = Math.round(Math.pow(k, e)); if (j <= K) { R[j] += cr[k]; I[j] += ci[k]; } }
    for (let k = 1; k <= K; k++) { cr[k] = R[k]; ci[k] = I[k]; }
  }
  // keep the fundamental audible (pitch stays put) and the overall power unchanged
  let p1 = 0; for (let k = 1; k <= K; k++) p1 += cr[k] * cr[k] + ci[k] * ci[k];
  const g = Math.sqrt(p0 / Math.max(1e-20, p1)); for (let k = 1; k <= K; k++) { cr[k] *= g; ci[k] *= g; }
}
/* ---------- cross synthesis ----------
   A cross lane makes this osc (the carrier, which keeps its pitch) take something from a source (the other osc or Pure).
   Spectral modes run on the carrier's harmonic table (looked up by frequency, so the two can be at different pitches);
   FM and sync run inside the oscillator; ring/AM, cycle interleave and impose run on its output. */
var ZORDER12 = ['osc1', 'osc2'], ZORDER21 = ['osc2', 'osc1'];
var ZXSPEC = { cross: 1, vocode: 1, max: 1, mean: 1, sum: 1, diff: 1, ileave: 1, xmorph: 1, resize: 1 };
var ZX_A = new Float32Array(520), ZX_B = new Float32Array(520), ZX_C = new Float32Array(520), ZX_D = new Float32Array(520), ZX_E = new Float32Array(520);
function zSmooth(src, dst, n, R) { for (let k = 1; k <= n; k++) { let s = 0, w = 0; for (let j = Math.max(1, k - R); j <= Math.min(n, k + R); j++) { const q = R + 1 - Math.abs(j - k); s += src[j] * q; w += q; } dst[k] = s / w; } }
// S = { cr, ci, K, f }: the source's harmonics (cos-form) and the frequency its harmonic 1 sits at
function zCrossSpec(t, a, b, cr, ci, K, fC, S) {
  if (!S || !(S.K > 0) || !(a > 0.0005) || !ZXSPEC[t]) return;
  let pc = 0; for (let k = 1; k <= K; k++) pc += cr[k] * cr[k] + ci[k] * ci[k];
  if (pc < 1e-20) return;
  const SK = Math.min(S.K, 512), sm = ZX_A; let ps = 0;
  for (let j = 1; j <= SK; j++) { sm[j] = Math.hypot(S.cr[j], S.ci[j]); ps += sm[j] * sm[j]; } sm[SK + 1] = 0;
  if (ps < 1e-20) return;
  const gS = Math.sqrt(pc / ps), ratio = fC / Math.max(1, S.f);   // carrier harmonic k sits at source harmonic k·ratio
  const at = (arr, h) => { if (h < 1) return h > 0.5 ? arr[1] * (h - 0.5) * 2 : 0; if (h >= SK) return 0; const i = h | 0, f = h - i; return arr[i] + (arr[i + 1] - arr[i]) * f; };
  const c1r = cr[1], c1i = ci[1], M = ZX_B;
  for (let k = 1; k <= K; k++) M[k] = Math.hypot(cr[k], ci[k]);
  if (t === 'resize') {   // the source's shape (levels + phases) at the carrier's pitch
    for (let k = 1; k <= K; k++) { const sr = k <= SK ? S.cr[k] * gS : 0, si = k <= SK ? S.ci[k] * gS : 0; cr[k] += (sr - cr[k]) * a; ci[k] += (si - ci[k]) * a; }
  } else if (t === 'xmorph') {   // A morphs the harmonic levels, B slides each harmonic toward where the source's harmonic sits
    const R = ZX_C, I = ZX_D; R.fill(0, 0, K + 2); I.fill(0, 0, K + 2);
    for (let j = 1; j <= K; j++) {
      const ms = j <= SK ? sm[j] * gS : 0, mm = M[j] + (ms - M[j]) * a; if (mm < 1e-9) continue;
      const pos = j + (j / ratio - j) * b, ux = M[j] > 1e-9 ? cr[j] / M[j] : 0, uy = M[j] > 1e-9 ? ci[j] / M[j] : -1, i = Math.floor(pos), f = pos - i;
      if (i >= 1 && i <= K) { R[i] += mm * (1 - f) * ux; I[i] += mm * (1 - f) * uy; }
      if (i + 1 >= 1 && i + 1 <= K) { R[i + 1] += mm * f * ux; I[i + 1] += mm * f * uy; }
    }
    for (let k = 1; k <= K; k++) { cr[k] = R[k]; ci[k] = I[k]; }
  } else {
    const T = ZX_E;
    if (t === 'vocode') {   // flatten the carrier with its own envelope, press the source's envelope on (B = formant shift, 50% = none)
      const Ec = ZX_C, Ss = ZX_D, sh = Math.pow(2, (b - 0.5) * 2);
      zSmooth(M, Ec, K, 3); zSmooth(sm, Ss, SK, 2); Ss[SK + 1] = 0;
      for (let k = 1; k <= K; k++) T[k] = M[k] / Math.max(Ec[k], 1e-9) * at(Ss, k * ratio / sh) * gS;
    } else for (let k = 1; k <= K; k++) {
      const sv = at(sm, k * ratio) * gS, m = M[k];
      T[k] = t === 'cross' ? sv : t === 'max' ? Math.max(m, sv) : t === 'mean' ? (m + sv) * 0.5 : t === 'sum' ? m + sv : t === 'diff' ? Math.max(0, m - sv) : (k & 1 ? m : sv);
    }
    for (let k = 1; k <= K; k++) { const m = M[k], tg = m + (T[k] - m) * a; if (m > 1e-9) { const g = tg / m; cr[k] *= g; ci[k] *= g; } else { cr[k] = 0; ci[k] = -tg; } }
  }
  // guardrails: the carrier keeps its fundamental (its pitch) and its overall power
  const m1o = Math.hypot(c1r, c1i), m1n = Math.hypot(cr[1], ci[1]);
  if (m1o > 1e-9 && m1n < 0.3 * m1o) { if (m1n > 1e-12) { const g = 0.3 * m1o / m1n; cr[1] *= g; ci[1] *= g; } else { cr[1] = c1r * 0.3; ci[1] = c1i * 0.3; } }
  let p1 = 0; for (let k = 1; k <= K; k++) p1 += cr[k] * cr[k] + ci[k] * ci[k];
  const g = Math.sqrt(pc / Math.max(1e-20, p1)); for (let k = 1; k <= K; k++) { cr[k] *= g; ci[k] *= g; }
}
function zSpecKey(cfg) { let o = ''; if (ZSPECW[cfg.warp]) o += '|' + cfg.warp + Math.round((cfg.warpAmt ?? 0.5) * 300); if (ZSPECW[cfg.warp2]) o += '|' + cfg.warp2 + Math.round((cfg.warpAmt2 ?? 0.5) * 300); return o; }
function zSpecLanes(cfg) { const o = []; for (const n of ['', '2']) { const t = cfg['warp' + n]; if (ZSPECW[t]) o.push(t, cfg['warpAmt' + n] ?? 0.5); } return o; }

/* ---------- unison styles ----------
   Each style is a list of intervals (semitones) for unison voices 1..8; voice 1 is the note itself.
   'unison' = classic detuned stack. Harmonic styles use the true harmonic ratios (12·log2 k). */
var ZUNI_STYLES = (function () {
  const h = k => 12 * Math.log2(k);
  return {
    octaves: [0, 12, 24, -12, 36, 19, 31, 43], power: [0, 7, 12, 19, 24, -12, 31, 36], fifths: [0, 7, 14, 21, 28, 35, 42, 49], fourths: [0, 5, 10, 15, 20, 25, 30, 35],
    harm: [1, 2, 3, 4, 5, 6, 7, 8].map(h), odd: [1, 3, 5, 7, 9, 11, 13, 15].map(h),
    major: [0, 4, 7, 12, 16, 19, 24, 28], minor: [0, 3, 7, 12, 15, 19, 24, 27], sus2: [0, 2, 7, 12, 14, 19, 24, 26], sus4: [0, 5, 7, 12, 17, 19, 24, 29],
    maj7: [0, 4, 7, 11, 12, 16, 19, 23], min7: [0, 3, 7, 10, 12, 15, 19, 22], dom7: [0, 4, 7, 10, 12, 16, 19, 22]
  };
})();
var ZMAJOR = [1, 0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 1];
var ZUNI_ORDER = [0, 1, -1, 0.5, -0.5, 0.75, -0.75, 0.25];
// nearest note in the scale (the scale definer's notes, on or off; C major if none are set). n may be fractional.
// a tie goes down (E major → E G B rather than E A B)
function zSnapNote(n, sc) {
  const st = sc && sc.steps && sc.steps.some(Boolean) ? sc.steps : ZMAJOR, root = (sc && sc.root) || 0, ok = m => st[(((m - root) % 12) + 12) % 12];
  const r = Math.round(n); if (ok(r)) return r;
  for (let d = 1; d < 12; d++) { const a = r + d, b = r - d, da = Math.abs(a - n), db = Math.abs(b - n); if (ok(a) && ok(b)) return db <= da ? b : a; if (ok(a)) return a; if (ok(b)) return b; }
  return r;
}

/* ---------- playhead LFO ---------- */
var ZSYNC = { '1/16': 0.25, '1/8': 0.5, '1/4': 1, '1/2': 2, '1/1': 4, '2/1': 8, '4/1': 16, '8/1': 32 };
// segment curve: c=0 linear, c>0 slow start, c<0 fast start
function zCurve(t, c) { return Math.abs(c) < 1e-3 ? t : (Math.exp(c * t) - 1) / (Math.exp(c) - 1); }
// points: [[x, y, curve], ...] with x from 0 to 1 (two points may share x for a jump)
function zBuildLfo(pts) {
  const N = 1024, tab = new Float32Array(N + 1); let j = 0;
  if (!pts || pts.length < 2) pts = [[0, 0, 0], [1, 1, 0]];
  for (let i = 0; i <= N; i++) {
    const x = i / N; while (j < pts.length - 2 && x > pts[j + 1][0]) j++;
    const a = pts[j], b = pts[j + 1], w = b[0] - a[0], t = w > 1e-9 ? Math.min(1, Math.max(0, (x - a[0]) / w)) : 1;
    tab[i] = a[1] + (b[1] - a[1]) * zCurve(t, a[2] || 0);
  }
  let tr = 0; for (let i = 1; i <= N; i++) tr += Math.abs(tab[i] - tab[i - 1]);
  return { tab, travel: Math.max(0.25, tr) };
}
var ZLFO_PRESETS = (function () {
  const sine = [[0, 0, 1.8], [0.25, 0.5, -1.8], [0.5, 1, 1.8], [0.75, 0.5, -1.8], [1, 0, 0]];
  return {
    'Saw up': [[0, 0, 0], [1, 1, 0]], 'Saw down': [[0, 1, 0], [1, 0, 0]], 'Triangle': [[0, 0, 0], [0.5, 1, 0], [1, 0, 0]], 'Sine': sine,
    'Square': [[0, 1, 0], [0.5, 1, 0], [0.5, 0, 0], [1, 0, 0]], 'Ramp + hold': [[0, 0, 0], [0.6, 1, 0], [1, 1, 0]],
    'Ease in-out': [[0, 0, 3], [0.5, 0.5, -3], [1, 1, 0]], 'Swell': [[0, 0, 4], [0.85, 1, -6], [1, 0, 0]],
    'Steps 4': [[0, 0, 0], [0.25, 0, 0], [0.25, 0.33, 0], [0.5, 0.33, 0], [0.5, 0.67, 0], [0.75, 0.67, 0], [0.75, 1, 0], [1, 1, 0]],
    'Bounce': [[0, 0, -3], [0.4, 1, 3], [0.55, 0.45, -3], [0.75, 1, 3], [1, 0, 0]],
    'Random smooth': 'rnd_smooth', 'Random steps': 'rnd_step'
  };
})();
function zLfoPreset(name) { const v = ZLFO_PRESETS[name]; return typeof v === 'string' ? { kind: v, preset: name, points: ZLFO_PRESETS['Saw up'].map(q => q.slice()) } : { kind: 'curve', preset: name, points: (v || ZLFO_PRESETS['Saw up']).map(q => q.slice()) }; }
function zPhVal(p, tot) {
  const x = tot + p.offset;
  if (p.kind === 'rnd_step') return zHash(Math.floor(x) * 31 + 7);
  if (p.kind === 'rnd_smooth') { const n = Math.floor(x), f = x - n, a = zHash(n * 31 + 7), b = zHash(n * 31 + 38); return a + (b - a) * (0.5 - 0.5 * Math.cos(Math.PI * f)); }
  const tb = p._tab; if (!tb) return zFrac(x);
  const f = zFrac(x) * 1024, i = f | 0, t = f - i; return tb[i] + (tb[i + 1] - tb[i]) * t;
}
function zPhCps(p, lenSec, bpm) {
  if (p.rateMode === 'hz') return p.rate;
  if (p.rateMode === 'sync') return (bpm / 60) / (ZSYNC[p.sync] || 4) * (p.rate < 0 ? -1 : 1);
  const region = Math.max(1e-3, Math.abs(p.end - p.start) * lenSec);
  const travel = p.kind === 'curve' || !p.kind ? (p._travel || 1) : 1;
  return p.rate / (region * travel);
}
function zPhState() { return { tot: 0, sm: 0, prevT: 0, init: false, done: false, ds: -1, dsId: null, du: 0 }; }
// advances one playhead for n samples, writing normalised positions (0..1) and jump flags
function zAdvance(st, p, cps, n, pos, jmp, moving, smoothOn, thr, g) {
  const inc = cps / ZSR;
  for (let i = 0; i < n; i++) {
    let tot = st.tot;
    if (p.once && Math.abs(tot) >= 1) { tot = tot > 0 ? 0.999999 : -0.999999; st.done = true; }
    const target = p.start + zPhVal(p, tot) * (p.end - p.start);
    let j = 0;
    if (!st.init) { st.sm = target; st.init = true; j = 1; }
    else if (Math.abs(target - st.prevT) > thr) { st.sm = target; j = 1; }
    else st.sm = smoothOn ? st.sm + (target - st.sm) * g : target;
    st.prevT = target; pos[i] = st.sm; jmp[i] = j;
    if (moving && !st.done) st.tot = tot + inc;
  }
}

/* ---------- modulation helpers (shared with the UI knobs) ---------- */
function zToU(v, c) { const lo = c.min, hi = c.max; return c.curve === 'log' ? Math.log(v / lo) / Math.log(hi / lo) : c.curve === 'sq' ? (Math.sign(v) * Math.sqrt(Math.abs(v) / hi) + 1) / 2 : (v - lo) / (hi - lo); }
function zFromU(u, c) { u = Math.min(1, Math.max(0, u)); const lo = c.min, hi = c.max; let v = c.curve === 'log' ? lo * Math.pow(hi / lo, u) : c.curve === 'sq' ? Math.sign(2 * u - 1) * hi * (2 * u - 1) ** 2 : lo + u * (hi - lo); if (c.step) v = Math.round(v / c.step) * c.step; return v; }
// one connection's offset (knob space) for source value m. rev: turn around at rp (fraction of the source's travel), ending at re × amount
function zModShape(c, m) {
  let b = c.bi ? m * 2 - 1 : m, sg = 1;
  if (c.rev) {
    const rp = Math.min(0.98, Math.max(0.02, c.rp ?? 0.5)), re = c.re ?? 0;
    if (c.bi) { sg = b < 0 ? -1 : 1; b = Math.abs(b); }
    b = (b <= rp ? b / rp : 1 - (1 - re) * (b - rp) / (1 - rp)) * sg;
  }
  return c.amt * b;
}
// scales: steps[12] relative to root
function zInScale(n, sc) { return !!sc.steps[(((n - sc.root) % 12) + 12) % 12]; }
function zDeg(n, k, sc) { if (!sc.steps.some(Boolean)) return n + k; let x = n; const d = k > 0 ? 1 : -1; for (let i = 0; i < Math.abs(k); i++) { let g = 0; do { x += d; } while (!zInScale(x, sc) && ++g < 13); } return x; }
function zScaleBend(n, steps, sc) { const lo = Math.floor(steps), fr = steps - lo, a = zDeg(n, lo, sc), b = zDeg(n, lo + 1, sc); return a + (b - a) * fr - n; }
function zScaleSnap(n, sc) { if (!sc || !sc.on || !sc.steps.some(Boolean) || zInScale(n, sc)) return n; for (let d = 1; d < 12; d++) { if (zInScale(n + d, sc)) return n + d; if (zInScale(n - d, sc)) return n - d; } return n; }
// playhead driven directly by a modulation source (mod wheel, envelope, LFO…)
function zDrive(st, p, val, n, pos, jmp, smoothOn, thr, g) {
  const target = p.start + Math.min(1, Math.max(0, val)) * (p.end - p.start), from = st.init ? st.prevT : target;
  for (let i = 0; i < n; i++) {
    const t = from + (target - from) * (i + 1) / n; let j = 0;
    if (!st.init) { st.sm = t; st.init = true; j = 1; }
    else if (Math.abs(t - st.prevT) > thr * 4) { st.sm = t; j = 1; }
    else st.sm = smoothOn ? st.sm + (t - st.sm) * g : t;
    st.prevT = t; pos[i] = st.sm; jmp[i] = j;
  }
}
// a route's response curve: points [[x,y]…] sorted by x, ends at x=0 and x=1 (missing = straight up-saw)
function zRc(pts, x) {
  if (!pts || pts.length < 2) return x; if (x <= pts[0][0]) return pts[0][1];
  for (let i = 1; i < pts.length; i++) if (x <= pts[i][0]) { const a = pts[i - 1], b = pts[i], t = (x - a[0]) / Math.max(1e-9, b[0] - a[0]); return a[1] + (b[1] - a[1]) * t; }
  return pts[pts.length - 1][1];
}
// a key / velocity chip map: the chip at or below x wins; no chips = spread evenly over lo‥hi
function zChipPos(ch, x, lo, hi) {
  if (ch && ch.length) { let best = null, low = ch[0]; for (const c of ch) { if (c.v <= x && (!best || c.v > best.v)) best = c; if (c.v < low.v) low = c; } return (best || low).pos; }
  return Math.min(1, Math.max(0, (x - lo) / (hi - lo)));
}
// key / velocity / step seq / arp as playhead: the source picks where a section starts; inside it the time LFO plays
// through (dlen = section length, dmode one-shot or ping-pong); a new step or note restarts the section
function zDriveSec(st, p, D, sk, vals, cps, n, pos, jmp, smoothOn, thr, g) {
  let s, id;
  if (D === 'vel') { s = zChipPos(p.chips, Math.round((vals.velr ?? 0.8) * 127), 1, 127); id = 'v'; }
  else if (D === 'key' || sk === 'arp') { const nt = (vals.note ?? 60) + (sk === 'arp' ? (vals[D + '_st'] || 0) : 0); s = zChipPos(p.chips, nt, 36, 84); id = sk === 'arp' ? (vals[D + '_i'] ?? 0) + ':' + nt : nt; }
  else { s = vals[D]; id = vals[D + '_i'] ?? 0; }
  if (p.drc) s = zRc(p.drc, s);
  const L = Math.max(0, Math.min(1, p.dlen || 0)), pp = p.dmode === 'pp';
  if (p.dretrig === 'change') id = Math.round(s * 1000);   // only a new section start restarts it
  if (st.dsId !== id || st.ds < 0) { st.dsId = id; st.ds = Math.min(1, Math.max(0, s)); st.du = 0; }
  const inc = L > 1e-4 ? Math.abs(cps) / ZSR / L : 0, span = p.end - p.start;
  for (let i = 0; i < n; i++) {
    const u = st.du, w = u % 2, f = pp ? (w < 1 ? w : 2 - w) : Math.min(1, u);
    const t = p.start + Math.min(1, st.ds + L * f) * span; let j = 0;
    if (!st.init) { st.sm = t; st.init = true; j = 1; }
    else if (Math.abs(t - st.prevT) > thr * 4) { st.sm = t; j = 1; }
    else st.sm = smoothOn ? st.sm + (t - st.sm) * g : t;
    st.prevT = t; pos[i] = st.sm; jmp[i] = j;
    if (inc) st.du = pp ? u + inc : Math.min(1, u + inc);
  }
}
// returns a copy of P with every modulated path offset in knob space (sources missing from vals are skipped)
function zApplyMods(P, groups, vals) {
  if (!groups || !groups.length) return P;
  const Q = Object.assign({}, P), done = {};
  for (const g of groups) {
    let sum = 0, any = false, semi = 0;
    for (const c of g.conns) {
      let m = vals[c.src]; if (m === undefined || !(c.max > c.min) || !Number.isFinite(c.amt)) continue; any = true; if (c.rc) m = zRc(c.rc, m);
      // an arpeggiator on a semitone knob plays exact notes (amount sign = direction)
      if (g.semi) { const st = vals[c.src + '_st']; if (st !== undefined) { if (c.amt) semi += c.amt > 0 ? st : -st; continue; } }
      if (c.via) { const w = vals[c.via]; if (w === undefined) continue; sum += zModShape(c, m) * w; } else sum += zModShape(c, m);
    }
    if (!any) continue;
    const parts = g.parts; let o = Q;
    for (let i = 0; i < parts.length - 1; i++) { const key = parts.slice(0, i + 1).join('.'); if (!done[key]) { o[parts[i]] = Object.assign({}, o[parts[i]]); done[key] = 1; } o = o[parts[i]]; }
    const last = parts[parts.length - 1], base = o[last]; if (typeof base !== 'number') continue;
    let nv = zFromU(zToU(base, g.conns[0]) + sum, g.conns[0]); if (semi) nv = Math.max(-48, Math.min(48, nv + semi)); if (Number.isFinite(nv)) o[last] = nv;   // guardrail: a bad connection never breaks the engine
  }
  return Q;
}
// ---- noise source (per voice, stereo-decorrelated, colour + tone, level-matched) ----
var ZNCOL = { white: 0, pink: 1, brown: 2, blue: 3 };
class ZNoise {
  constructor() { this.s = ((Math.random() * 4294967295) >>> 0) || 7; this.p0 = 0; this.p1 = 0; this.p2 = 0; this.p3 = 0; this.p4 = 0; this.p5 = 0; this.p6 = 0; this.b = 0; this.w1 = 0; this.lp = 0; }
  white() { let s = this.s; s ^= s << 13; s ^= s >>> 17; s ^= s << 5; this.s = s >>> 0; return this.s / 2147483648 - 1; }
  next(col) {
    const w = this.white();
    if (col === 1) {   // pink (Paul Kellet)
      this.p0 = 0.99886 * this.p0 + w * 0.0555179; this.p1 = 0.99332 * this.p1 + w * 0.0750759; this.p2 = 0.969 * this.p2 + w * 0.153852;
      this.p3 = 0.8665 * this.p3 + w * 0.3104856; this.p4 = 0.55 * this.p4 + w * 0.5329522; this.p5 = -0.7616 * this.p5 - w * 0.016898;
      const o = this.p0 + this.p1 + this.p2 + this.p3 + this.p4 + this.p5 + this.p6 + w * 0.5362; this.p6 = w * 0.115926; return o * 0.085;
    }
    if (col === 2) { this.b = (this.b + 0.02 * w) / 1.02; return this.b * 2.6; }
    if (col === 3) { const o = w - this.w1; this.w1 = w; return o * 0.36; }
    return w * 0.5;
  }
}
// tone filter for the noise source, and a level table measured once at load so every colour × tone sits at the same loudness
function zNoiseA(tone) { const fc = tone < 0 ? 20000 * Math.pow(150 / 20000, -tone) : 20 * Math.pow(8000 / 20, tone); return 1 - Math.exp(-TWO_PI * Math.min(fc, 0.45 * ZSR) / ZSR); }
var ZNOISEG = (function () {
  const T = []; for (let c = 0; c < 4; c++) { const row = []; for (let t = 0; t <= 20; t++) {
    const tone = t / 10 - 1, a = zNoiseA(tone), z = new ZNoise(); z.s = 12345; let ss = 0; const N = 16384;
    for (let i = 0; i < N + 2048; i++) { let x = z.next(c); if (tone < -0.02) { z.lp += (x - z.lp) * a; x = z.lp; } else if (tone > 0.02) { z.lp += (x - z.lp) * a; x -= z.lp; } if (i >= 2048) ss += x * x; }
    row.push(Math.min(12, 0.29 / Math.sqrt(ss / N + 1e-12))); } T.push(row); }
  return T;
})();
// slots that can be an envelope, LFO, step sequencer or arpeggiator
var ZMSLOT = ['env2', 'env3', 'lfo1', 'lfo2', 'lfo3'];
function zSlotKind(P, s) { const m = P.mk && P.mk[s]; return (m && m.kind) || (s[0] === 'e' ? 'env' : 'lfo'); }
function zSlotObj(P, s, kind) { if (kind === (s[0] === 'e' ? 'env' : 'lfo')) return P[s]; const m = P.mk && P.mk[s]; return m ? m[kind] : null; }
// step sequencer / arp: st.tot counts steps; arp returns semitones through out[s + '_st'] (exact pitch on .semi targets)
function zSeqVal(O, st, n, moving, bpm, arp, out, s) {
  const steps = O.steps || [], len = Math.max(1, Math.min(steps.length || 1, (O.len | 0) || steps.length || 1));
  if (O.once && st.tot >= len) { st.tot = len - 1e-6; st.done = true; }
  if (st.tot < 0) st.tot = 0;
  const x = st.tot, i = Math.floor(x) % len, f = x - Math.floor(x); out[s + '_i'] = Math.floor(x);
  if (moving && !st.done) st.tot += Math.abs(zPhCps(O, 1, bpm)) * n / ZSR;
  if (arp) {
    let k = i, g = 0; while (steps[k] == null && g++ < len) k = (k - 1 + len) % len;   // an empty step holds the last note
    let sm = Number.isFinite(steps[k]) ? steps[k] : 0;
    if (O.pure) {   // scale purity: the played note + step snaps to the nearest note the sequence itself uses (as pitch classes, root = C)
      const nt = out.note ?? 60, T = nt + sm; let best = T, bd = 99;
      for (let j = 0; j < len; j++) { const q = steps[j]; if (!Number.isFinite(q)) continue; const pc = ((q % 12) + 12) % 12; for (let oc = -1; oc <= 1; oc++) { const c = Math.round((T - pc) / 12 + oc) * 12 + pc, dd = Math.abs(c - T) + (c > T ? 0.01 : 0); if (dd < bd) { bd = dd; best = c; } } }
      sm = best - nt;
    }
    out[s + '_st'] = sm; return Math.min(1, Math.max(0, 0.5 + sm / 48));
  }
  const a = Number.isFinite(steps[i]) ? steps[i] : 0, b = Number.isFinite(steps[(i + 1) % len]) ? steps[(i + 1) % len] : 0, sm = Math.min(1, Math.max(0, O.smooth || 0));
  if (sm > 0.001 && f > 1 - sm) { let t = (f - (1 - sm)) / sm; t = t * t * (3 - 2 * t); return a + (b - a) * t; }
  return a;
}
// Scala-style microtuning: maps a (possibly gliding) MIDI pitch to a tuned pitch in semitones
function zTuneMap(T, n) { const L = T.cents.length, base = T.base ?? 60, d = n - base, o = Math.floor(d / L), g = d - o * L; return base + ((g === 0 ? 0 : T.cents[g - 1]) + o * T.cents[L - 1]) / 100; }
function zTune(T, p) { if (!T || !T.on || !T.cents || !T.cents.length || !(T.cents[T.cents.length - 1] > 0)) return p; const n = Math.floor(p), f = p - n, a = zTuneMap(T, n); return f > 1e-6 ? a + (zTuneMap(T, n + 1) - a) * f : a; }
// master EQ (low shelf, mid peak, high shelf) + stereo width
class ZMasterEQ {
  constructor() { this.key = ''; this.c = []; this.z = [new Float32Array(4), new Float32Array(4), new Float32Array(4), new Float32Array(4), new Float32Array(4), new Float32Array(4)]; this.w = 1; }
  process(E, L, R, n) {
    const key = [E.low, E.lowF, E.mid, E.midF, E.midQ, E.high, E.highF].join(',');
    if (key !== this.key) { this.key = key; this.c = [zBq('ls', E.lowF ?? 120, 0.707, E.low || 0), zBq('peak', E.midF ?? 1000, E.midQ ?? 0.7, E.mid || 0), zBq('hs', E.highF ?? 6000, 0.707, E.high || 0)]; }
    for (let b = 0; b < 3; b++) {
      const g = b === 0 ? E.low : b === 1 ? E.mid : E.high; if (!g || Math.abs(g) < 0.05) continue;
      const [b0, b1, b2, a1, a2] = this.c[b];
      for (let ch = 0; ch < 2; ch++) { const x = ch ? R : L, z = this.z[b * 2 + ch]; let x1 = z[0], x2 = z[1], y1 = z[2], y2 = z[3]; for (let i = 0; i < n; i++) { const xi = x[i], y = b0 * xi + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = xi; y2 = y1; y1 = y; x[i] = y; } z[0] = x1; z[1] = x2; z[2] = Math.abs(y1) < 1e-20 ? 0 : y1; z[3] = Math.abs(y2) < 1e-20 ? 0 : y2; }
    }
    const tw = Math.min(2, Math.max(0, E.width ?? 1)), w0 = this.w; this.w = tw;
    if (Math.abs(tw - 1) > 1e-3 || Math.abs(w0 - 1) > 1e-3) {
      for (let i = 0; i < n; i++) { const w = w0 + (tw - w0) * (i + 1) / n, m = (L[i] + R[i]) * 0.5, sd = (L[i] - R[i]) * 0.5 * w, g = w > 1 ? 1 / Math.sqrt(1 + (w - 1) * 0.5) : 1; L[i] = (m + sd) * g; R[i] = (m - sd) * g; }
    }
  }
}
var ZMODSRC = ['env1', 'env2', 'env3', 'lfo1', 'lfo2', 'lfo3', 'm1', 'm2', 'm3', 'm4', 'vel', 'key', 'mw'];

/* ---------- small DSP helpers ---------- */
function zCubic(x, pos) {
  const i = Math.floor(pos), t = pos - i;
  const xm = x[i - 1] || 0, x0 = x[i] || 0, x1 = x[i + 1] || 0, x2 = x[i + 2] || 0;
  const c1 = 0.5 * (x1 - xm), c2 = xm - 2.5 * x0 + 2 * x1 - 0.5 * x2, c3 = 0.5 * (x2 - xm) + 1.5 * (x0 - x1);
  return ((c3 * t + c2) * t + c1) * t + x0;
}
class ZRand { constructor(s) { this.s = (s | 0) || 1; } next() { this.s = (Math.imul(this.s, 1664525) + 1013904223) | 0; return (this.s >>> 0) / 4294967296; } }

// raw sample reader: cubic interpolation, ghost crossfade on jumps, speed-tracking anti-alias
class ZRaw {
  constructor() { this.init = false; this.last = 0; this.vel = 1; this.gpos = 0; this.gvel = 0; this.gg = 0; this.a1 = 0; this.a2 = 0; this.b1 = 0; this.b2 = 0; this.l = 0; this.r = 0; this.aa = false; }
  reset() { this.init = false; this.gg = 0; this.a1 = this.a2 = this.b1 = this.b2 = 0; }
  read(s, pos, jumped) {
    if (!this.init) { this.init = true; this.last = pos; jumped = false; }
    let v = pos - this.last;
    if (jumped) { this.gpos = this.last + this.vel; this.gvel = this.vel; this.gg = 1; }
    else this.vel += (v - this.vel) * 0.02;
    let l = zCubic(s.L, pos), r = s.mono ? l : zCubic(s.R, pos);
    if (this.gg > 0) {
      const gl = zCubic(s.L, this.gpos), gr = s.mono ? gl : zCubic(s.R, this.gpos);
      const a = this.gg, wm = Math.sin((1 - a) * Math.PI / 2), wg = Math.sin(a * Math.PI / 2);
      l = l * wm + gl * wg; r = r * wm + gr * wg;
      this.gpos += this.gvel; this.gg -= 1 / (0.012 * ZSR); if (this.gg < 0) this.gg = 0;
    }
    const av = Math.abs(this.vel);
    this.aa = av > 1.05;
    if (this.aa) {
      const fc = Math.min(0.45, 0.45 / av) * ZSR, k = 1 - Math.exp(-TWO_PI * fc / ZSR);
      this.a1 += (l - this.a1) * k; this.a2 += (this.a1 - this.a2) * k; l = this.a2;
      this.b1 += (r - this.b1) * k; this.b2 += (this.b1 - this.b2) * k; r = this.b2;
    } else { this.a1 = this.a2 = l; this.b1 = this.b2 = r; }
    this.last = pos; this.l = l; this.r = r;
  }
}

// transient grains: replay the original attack at original speed
class ZGrains {
  constructor() { this.g = []; this.l = 0; this.r = 0; }
  reset() { this.g.length = 0; }
  add(start, delay, gain) { if (this.g.length < 8) this.g.push({ p: start, t: -delay, gain }); }
  tick(s) {
    let l = 0, r = 0; const g = this.g; const fi = 0.001 * ZSR, ho = 0.015 * ZSR, fo = 0.055 * ZSR;
    for (let i = g.length - 1; i >= 0; i--) {
      const q = g[i];
      if (q.t >= 0) {
        const t = q.t; let e = t < fi ? t / fi : t < ho ? 1 : 0.5 + 0.5 * Math.cos(Math.PI * (t - ho) / fo);
        e *= q.gain; const idx = q.p + t;
        const a = s.L[idx | 0] || 0, b = s.mono ? a : (s.R[idx | 0] || 0);
        l += a * e; r += b * e;
        if (t > ho + fo) { g.splice(i, 1); continue; }
      }
      q.t++;
    }
    this.l = l; this.r = r;
  }
  fire(s, from, to, delay, gain, led) {
    const on = s.onsets; if (!on.length || to <= from) return;
    for (let i = 0; i < on.length; i++) { const os = on[i]; if (os > from && os <= to) { this.add(os - 0.003 * ZSR, delay, gain); if (led) led.trans = 1; } }
  }
}

/* ---------- Glide reader: phase-locked spectral scrubbing ---------- */
var ZNOOPS = [], ZPOST = [0, 0], ZHANN_N = null, ZHANN_H = null, ZFFT_N = null;
function zPartNorm(L, R, n, p0, p1) { if (p1 < 1e-20 || p0 < 1e-20) return; const g = Math.min(4, Math.pow(p0 / p1, 0.35)); for (let k = 0; k < n; k++) { L[k] *= g; R[k] *= g; } }   // partial loudness compensation (keeps a little of the change)
class ZGlide {
  constructor(seed) {
    const { N, H, B } = Z;
    this.xr = [new Float32Array(N), new Float32Array(N)]; this.xwL = [0, 0]; this.xre = new Float32Array(N); this.xim = new Float32Array(N); this.xm = new Float32Array(B); this.xe = new Float32Array(B); this.xe2 = new Float32Array(B);
    this.phOut = new Float32Array(B); this.olaL = new Float32Array(N); this.olaR = new Float32Array(N);
    this.re = new Float32Array(N); this.im = new Float32Array(N); this.outL = new Float32Array(H); this.outR = new Float32Array(H);
    this.rnd = new ZRand(seed); this.raw = new ZRaw(); this.grains = new ZGrains();
    // pure morphs: working spectrum (magnitudes + inst. frequency), holds, scratch for moved partials, per-morph state
    this.mL = new Float32Array(B); this.mR = new Float32Array(B); this.mO = new Float32Array(B);
    this.fzL = new Float32Array(B); this.fzR = new Float32Array(B); this.fzO = new Float32Array(B); this.acL = new Float32Array(B); this.acR = new Float32Array(B);
    this.tL = new Float32Array(B + 2); this.tR = new Float32Array(B + 2); this.tO = new Float32Array(B + 2); this.tW = new Float32Array(B + 2); this.pk = new Float32Array(B);
    this.ops = ZNOOPS; this.cx = null; this.seed = seed; this.swG = new ZGrains(); this.cloud = [];
    this.reset();
  }
  reset() { this.idx = Z.H; this.init = false; this.olaL.fill(0); this.olaR.fill(0); this.lastS = 0; this.vel = 1; this.jumpFlag = false; this.rawMix = 0; this.rawTarget = 0; this.raw.reset(); this.grains.reset();
    this.hc = 0; this.dOff = 0; this.stOn = false; this.stT0 = 0; this.stStart = 0; this.stLen = 1; this.stRep = 2; this.arpPh = 0; this.tuneR = 1; this.fzInit = false; this.acL.fill(0); this.acR.fill(0);
    this.acRef = 0; this.swG.reset(); this.swIdx = 0; this.lastPs = -1; this.onI = -1; this.crossed = false; this.cloud.length = 0; this.cAcc = 0; }
  setOps(ops, cx) { this.ops = ops; this.cx = cx; let fz = false, ac = false; for (const o of ops) { if (o.t === 'freeze') fz = true; if (o.t === 'accu') ac = true; } if (!fz) this.fzInit = false; if (!ac && this.acL[1] !== 0) { this.acL.fill(0); this.acR.fill(0); } }
  tick(proc, s, posS, jumped) {
    const { N, H } = Z;
    if (jumped) this.jumpFlag = true;
    if (this.idx >= H) { this.hop(proc, s, posS); this.idx = 0; }
    let l = this.outL[this.idx], r = this.outR[this.idx]; this.idx++;
    this.rawMix += (this.rawTarget - this.rawMix) * (1 / (0.04 * ZSR));
    if (this.rawMix > 0.001) {
      this.raw.read(s, posS - (N / 2) * this.vel, jumped);
      const m = this.rawMix; l = l * (1 - m) + this.raw.l * m; r = r * (1 - m) + this.raw.r * m;
    } else this.raw.init = false;
    this.grains.tick(s); l += this.grains.l; r += this.grains.r;
    if (this.ops.length) { const o = this.post(s, posS, l, r); l = o[0]; r = o[1]; }
    this.l = l; this.r = r;
  }
  // transient shaper / transient swap / granular cloud: per sample, on the output
  post(s, posS, l, r) {
    const on = s.onsets, tau = 0.025 * s.sr, out = ZPOST;
    let d = 1e9;
    if (on.length) {   // distance from the last onset (index kept between calls, re-found after jumps)
      if (this.onI < 0 || Math.abs(posS - this.lastPs) > 4096) { let lo = 0, hi = on.length - 1, k = -1; while (lo <= hi) { const m = (lo + hi) >> 1; if (on[m] <= posS) { k = m; lo = m + 1; } else hi = m - 1; } this.onI = k; }
      else { while (this.onI + 1 < on.length && on[this.onI + 1] <= posS) { this.onI++; this.crossed = true; } while (this.onI >= 0 && on[this.onI] > posS) this.onI--; }
      if (this.onI >= 0) d = posS - on[this.onI];
    }
    const crossed = this.crossed && posS > this.lastPs; this.crossed = false; this.lastPs = posS;
    for (const op of this.ops) {
      if (op.t === 'tshape') { const e = Math.exp(-d / tau), g = Math.min(3, Math.max(0, (1 + (op.a - 0.5) * 3 * e) * (1 + (op.b - 0.5) * 1.6 * (1 - e)))); l *= g; r *= g; }
      else if (op.t === 'tswap') {
        const t = this.cx && this.cx.samples[op.smp];
        if (t && t.onsets.length) {
          if (crossed) { this.swG.add(Math.max(0, t.onsets[this.swIdx % t.onsets.length] - 0.003 * t.sr), 0, op.a * 1.2); this.swIdx++; }
          const g = 1 - op.a * 0.85 * Math.exp(-d / tau); this.swG.tick(t); l = l * g + this.swG.l; r = r * g + this.swG.r;
        }
      } else if (op.t === 'grain') {   // a cloud of short, un-repitched grains sprayed around the playhead
        const rate = 4 + op.a * op.a * 70, c = this.cloud, rn = this.rnd;
        this.cAcc += rate / ZSR;
        while (this.cAcc >= 1) { this.cAcc -= 1; if (c.length < 32) { const len = (0.04 + rn.next() * 0.08) * s.sr; c.push({ p: Math.max(0, Math.min(s.len - len - 2, posS + (rn.next() * 2 - 1) * op.b * 0.3 * s.sr - len / 2)), t: 0, len, pan: (rn.next() * 2 - 1) * (0.2 + op.b * 0.6) }); } }
        let gl = 0, gr = 0;
        for (let i = c.length - 1; i >= 0; i--) {
          const q = c[i], w = 0.5 - 0.5 * Math.cos(TWO_PI * q.t / q.len), x = q.p + q.t, xi = x | 0, f = x - xi;
          const a1 = (s.L[xi] || 0) + ((s.L[xi + 1] || 0) - (s.L[xi] || 0)) * f, b1 = s.mono ? a1 : (s.R[xi] || 0) + ((s.R[xi + 1] || 0) - (s.R[xi] || 0)) * f;
          gl += a1 * w * (1 - q.pan) * 0.7071 * 1.414; gr += b1 * w * (1 + q.pan) * 0.7071 * 1.414; q.t++; if (q.t >= q.len) c.splice(i, 1);
        }
        const nrm = 1.5 / Math.sqrt(Math.max(1, rate * 0.08)), wet = Math.min(1, op.a * 1.5);
        l = l * (1 - wet) + gl * nrm * wet; r = r * (1 - wet) + gr * nrm * wet;
      }
    }
    out[0] = l; out[1] = r; return out;
  }
  hop(proc, s, posS) {
    const { N, H, B } = Z; const F = s.F;
    let jump = !this.init || this.jumpFlag;
    let vel = jump ? this.vel : (posS - this.lastS) / H;
    if (!jump) this.vel += (vel - this.vel) * 0.5;
    const slow = Math.abs(this.vel) < 0.75, ops = this.ops, nop = ops.length;
    this.rawTarget = (!jump && nop === 0 && Math.abs(vel - 1) < 0.015) ? 1 : 0;   // morphs need the spectral path, so no raw bypass
    if (!jump && slow && vel > 0) this.grains.fire(s, this.lastS, posS, N / 2, 1, proc.led);
    if (jump && this.init) proc.led.smooth = 1;
    let rp = slow ? zRemap(s, posS) : posS, pe;
    if (nop) {   // time morphs: which part of the sample gets read
      for (const op of ops) if (op.t === 'elastic') rp = this.elastic(s, rp, op.a);
      pe = rp / H;
      for (const op of ops) {
        if (op.t === 'stutter') {
          const bpm = (this.cx && this.cx.bpm) || 120, sl = Math.max(1, Math.round([0.125, 0.25, 0.5, 1][Math.round(op.b * 3)] * 60 / bpm * s.sr / H));
          if (!this.stOn && this.hc % sl === 0 && zHash(this.hc * 1.37 + this.seed) < op.a) { this.stOn = true; this.stStart = pe; this.stT0 = this.hc; this.stLen = sl; this.stRep = 2 + Math.floor(zHash(this.hc * 3.1 + 7) * 3); }
          if (this.stOn) { const k = this.hc - this.stT0; if (k >= this.stLen * this.stRep) this.stOn = false; else { pe = this.stStart + (k % this.stLen); if (k > 0 && k % this.stLen === 0) jump = true; } }
        } else if (op.t === 'drunk') { this.dOff += (this.rnd.next() - 0.5) * (0.5 + op.b * 4); const R = op.a * 24; this.dOff = Math.max(-R, Math.min(R, this.dOff)); pe += this.dOff; }
        else if (op.t === 'shuffle') { const Ls = 2 + Math.round(op.b * 14), sg = Math.floor(pe / Ls); if (zHash(sg * 7.7 + 1) < op.a) { const grp = Math.floor(sg / 4), pw = Math.floor(zHash(grp * 13.1 + (sg & 3)) * 4); pe = (grp * 4 + pw) * Ls + (pe - sg * Ls); } }
        else if (op.t === 'weave') { const Pw = 2 + Math.round(op.b * 14), x = (this.hc % (2 * Pw)) / Pw, tri = x < 1 ? x : 2 - x; pe += op.a * 12 * (tri * 2 - 1); }
      }
    } else pe = rp / H;
    this.hc++;
    pe = Math.min(F - 1.001, Math.max(0, pe));
    const f0 = Math.floor(pe), a = pe - f0, fn = a < 0.5 ? f0 : f0 + 1;
    const o0 = f0 * B, o1 = o0 + B, on = fn * B;
    const ph = this.phOut, reg = s.region, om = s.omega, pm = s.phM, low = s.lowBin, rnd = this.rnd;
    // working spectrum for this hop
    const WL = this.mL, WR = this.mR, WO = this.mO, sL = s.magL, sR = s.magR;
    for (let k = 0; k < B; k++) { WL[k] = sL[o0 + k] + (sL[o1 + k] - sL[o0 + k]) * a; WR[k] = s.mono ? WL[k] : sR[o0 + k] + (sR[o1 + k] - sR[o0 + k]) * a; WO[k] = om[o0 + k] + (om[o1 + k] - om[o0 + k]) * a; }
    let moved = false;
    if (nop) moved = this.spectral(s, f0, on, low);
    if (jump) { for (let k = 0; k < B; k++) ph[k] = pm[on + k]; }
    else if (moved) { for (let k = 0; k < B; k++) { ph[k] += H * WO[k]; if (ph[k] > 1e4 || ph[k] < -1e4) ph[k] = zPrinc(ph[k]); } }
    else {
      for (let k = 0; k < B; k++) {
        const r = reg[on + k];
        if (r === k || (r < 0 && k < low)) { ph[k] += H * WO[k]; if (ph[k] > 1e4 || ph[k] < -1e4) ph[k] = zPrinc(ph[k]); }
        else if (r < 0) ph[k] = ((rnd.next() * 4096) | 0) / ZTK;
      }
      for (let k = 0; k < B; k++) { const r = reg[on + k]; if (r >= 0 && r !== k) ph[k] = ph[r] + (pm[on + k] - pm[on + r]); }
    }
    const re = this.re, im = this.im, dL = s.dL, dR = s.dR;
    for (let k = 0; k < B; k++) {
      const ml = WL[k], mr = WR[k];
      const pl = ph[k] + (dL ? dL[on + k] : 0), pr = ph[k] + (dR ? dR[on + k] : 0);
      let xlr, xli, xrr, xri;
      const cl = zCos(pl), sl = zSin(pl);
      if (s.mono) { xlr = ml * cl; xli = ml * sl; xrr = xlr; xri = xli; }
      else { xlr = ml * cl; xli = ml * sl; xrr = mr * zCos(pr); xri = mr * zSin(pr); }
      if (k === 0 || k === B - 1) { xli = 0; xri = 0; }
      re[k] = xlr - xri; im[k] = xli + xrr;
      if (k > 0 && k < B - 1) { re[N - k] = xlr + xri; im[N - k] = -xli + xrr; }
    }
    proc.fft.transform(re, im, true);
    const w = proc.win, sc = 1 / 1.5, oL = this.olaL, oR = this.olaR;
    for (let n = 0; n < N; n++) { oL[n] += re[n] * w[n] * sc; oR[n] += im[n] * w[n] * sc; }
    this.outL.set(oL.subarray(0, H)); this.outR.set(oR.subarray(0, H));
    oL.copyWithin(0, H); oR.copyWithin(0, H); oL.fill(0, N - H); oR.fill(0, N - H);
    this.lastS = posS; this.jumpFlag = false; this.init = true;
  }
  elastic(s, rp, a) {   // inside each transient-to-transient segment the read speeds through the attack and lingers on the tail
    const on = s.onsets; if (!on.length || a < 0.001) return rp;
    let lo = 0, hi = on.length - 1, k = -1; while (lo <= hi) { const m = (lo + hi) >> 1; if (on[m] <= rp) { k = m; lo = m + 1; } else hi = m - 1; }
    const o0 = k >= 0 ? on[k] : 0, o1 = k + 1 < on.length ? on[k + 1] : s.len, Ls = Math.max(1, o1 - o0), u = Math.min(1, Math.max(0, (rp - o0) / Ls));
    return o0 + (1 - Math.pow(1 - u, 1 + a * 3)) * Ls;
  }
  // spectral, pitch and layer morphs on the working spectrum; returns true when partials were moved
  // feed the latest source audio for a cross lane (ring of N samples)
  feedX(lane, buf, n) { const R = this.xr[lane], N = R.length; let w = this.xwL[lane]; for (let i = 0; i < n; i++) { R[w] = buf[i]; w = (w + 1) % N; } this.xwL[lane] = w; }
  // spectral cross modes on the sample: the source's spectrum (from its own audio) meets the sample's, bin by bin
  xspec(op, WL, WR) {
    const { N, B } = Z, R = this.xr[op.ring], re = this.xre, im = this.xim, W = ZHANN_N || (ZHANN_N = zHann(N)), w0 = this.xwL[op.ring];
    const Hn = N >> 1, W2 = ZHANN_H || (ZHANN_H = zHann(Hn)); for (let i = 0; i < N; i++) { im[i] = 0; re[i] = i < Hn ? R[(w0 + Hn + i) % N] * W2[i] : 0; }   // newest 1024 samples, zero-padded: ~23 ms instead of ~46
    (ZFFT_N || (ZFFT_N = new ZFFT(N))).transform(re, im, false);
    const SM = this.xm; let ps = 0, pp = 0;
    for (let k = 0; k < B; k++) { SM[k] = Math.hypot(re[k], im[k]); ps += SM[k] * SM[k]; const m = (WL[k] + WR[k]) * 0.5; pp += m * m; }
    if (ps < 1e-14 || pp < 1e-14) return;
    const g0 = Math.sqrt(pp / ps), a = op.a, b = op.b, t = op.t;
    for (let k = 0; k < B; k++) SM[k] *= g0;
    let p0 = 0, p1 = 0;
    const env = (E) => {   // smoothed spectral envelope (≈ 1/5 octave), prefix sums: E holds the magnitudes on entry
      const cs = this.xre; cs[0] = 0; for (let k = 0; k < B; k++) cs[k + 1] = cs[k] + E[k];
      for (let k = 0; k < B; k++) { const h = Math.max(1, Math.round(k * 0.07)), j0 = Math.max(0, k - h), j1 = Math.min(B - 1, k + h); E[k] = (cs[j1 + 1] - cs[j0]) / (j1 - j0 + 1) + 1e-9; }
    };
    if (t === 'vocode') { this.xe.set(SM); env(this.xe); for (let k = 0; k < B; k++) this.xe2[k] = (WL[k] + WR[k]) * 0.5; env(this.xe2); }
    const sh = Math.pow(2, (b - 0.5) * 2);
    for (let k = 1; k < B; k++) {
      const m = (WL[k] + WR[k]) * 0.5 + 1e-12, T = SM[k]; p0 += WL[k] * WL[k] + WR[k] * WR[k]; let tg;
      if (t === 'cross' || t === 'resize') tg = T;
      else if (t === 'vocode') { const ks = Math.min(B - 1, k / sh), k0 = Math.floor(ks), f = ks - k0, es = this.xe[k0] + (this.xe[Math.min(B - 1, k0 + 1)] - this.xe[k0]) * f; tg = m * es / this.xe2[k]; }
      else if (t === 'max') tg = Math.max(m, T); else if (t === 'mean') tg = (m + T) * 0.5; else if (t === 'sum') tg = m + T; else if (t === 'diff') tg = Math.max(0, m - T * 1.2);
      else if (t === 'ileave') tg = Math.floor(Math.log2(k + 1) * 3) & 1 ? T : m;
      else if (t === 'xmorph') tg = Math.pow(m, 1 - b) * Math.pow(T + 1e-12, b);
      else tg = m;
      const g = Math.min(30, Math.pow(Math.max(0, tg) / m, a)); WL[k] *= g; WR[k] *= g; p1 += WL[k] * WL[k] + WR[k] * WR[k];
    }
    zPartNorm(WL, WR, B, p0, p1);
  }
  spectral(s, f0, on, low) {
    const { N, H, B } = Z, WL = this.mL, WR = this.mR, WO = this.mO, reg = s.region, sr = s.sr;
    let moved = false;
    for (const op of this.ops) {
      const a = op.a, b = op.b;
      if (op.x) { this.xspec(op, WL, WR); continue; }
      switch (op.t) {
        case 'freeze': {   // hold the spectrum (A), let it drift slowly toward the live one (B = smear)
          const FL = this.fzL, FR = this.fzR, FO = this.fzO;
          if (!this.fzInit) { FL.set(WL); FR.set(WR); FO.set(WO); this.fzInit = true; }
          let pl = 0, ph2 = 0; for (let k = 0; k < B; k++) { pl += WL[k] * WL[k] + WR[k] * WR[k]; ph2 += FL[k] * FL[k] + FR[k] * FR[k]; }
          const r = pl > ph2 * 1.2 ? Math.max(0.5 * (1 - b * 0.8), (1 - a) * (1 - a)) : (1 - a) * (1 - a) * (1 - 0.9 * b);
          for (let k = 0; k < B; k++) { FL[k] += (WL[k] - FL[k]) * r; FR[k] += (WR[k] - FR[k]) * r; FO[k] += (WO[k] - FO[k]) * r; WL[k] = FL[k]; WR[k] = FR[k]; WO[k] = FO[k]; }
          break;
        }
        case 'blur': {   // average the frames around the playhead (CDP blur)
          const R = Math.round(a * 12); if (!R) break; const F = s.F, mL = s.magL, mR = s.magR, i0 = Math.max(0, f0 - R), i1 = Math.min(F - 1, f0 + R), n = i1 - i0 + 1;
          for (let k = 0; k < B; k++) { let x = 0, y = 0; for (let f = i0; f <= i1; f++) { x += mL[f * B + k]; y += s.mono ? 0 : mR[f * B + k]; } WL[k] = x / n; WR[k] = s.mono ? WL[k] : y / n; }
          break;
        }
        case 'trace': {   // keep only the N loudest partials (CDP hilite trace)
          const pk = this.pk; let cnt = 0;
          for (let k = 0; k < B; k++) if (reg[on + k] === k) pk[cnt++] = WL[k] + WR[k];
          const keep = Math.max(2, Math.round(2 + 150 * (1 - a) * (1 - a)));
          let thr = 0; if (cnt > keep) { const arr = Array.from(pk.subarray(0, cnt)).sort((x, y) => y - x); thr = arr[keep - 1]; }
          for (let k = 0; k < B; k++) { const r = reg[on + k]; const g = r >= 0 ? ((WL[r] + WR[r]) >= thr ? 1 : 0) : 1 - a; if (g !== 1) { WL[k] *= g; WR[k] *= g; } }
          break;
        }
        case 'arp': {   // a spotlight sweeping up and down through the partials (CDP hilite arpeggiate)
          this.arpPh += H / sr * (0.1 + b * b * 6); const x = this.arpPh % 2, tri = x < 1 ? x : 2 - x, lo = Math.log2(80), hi = Math.log2(8000), c = lo + (hi - lo) * tri;
          let p0 = 0, p1 = 0; for (let k = 1; k < B; k++) { p0 += WL[k] * WL[k] + WR[k] * WR[k]; const d = (Math.log2(k * sr / N) - c) / 0.6, g = 1 - a + a * 1.8 * Math.exp(-d * d); WL[k] *= g; WR[k] *= g; p1 += WL[k] * WL[k] + WR[k] * WR[k]; }
          zPartNorm(WL, WR, B, p0, p1);
          break;
        }
        case 'accu': {   // partials ring on after they fade (CDP focus accu); B = 1 even decay … 0 highs fade first
          const T = 0.1 + a * a * 8, d = Math.exp(-H / (sr * T)), AL = this.acL, AR = this.acR;
          let pl = 0, pa = 0; for (let k = 0; k < B; k++) { pl += WL[k] * WL[k] + WR[k] * WR[k]; const dk = Math.pow(d, 1 + (1 - b) * 2 * k / B); AL[k] = Math.max(WL[k], AL[k] * dk); AR[k] = Math.max(WR[k], AR[k] * dk); pa += AL[k] * AL[k] + AR[k] * AR[k]; }
          this.acRef = Math.max(pl, (this.acRef || 0) * Math.exp(-H / sr)); const lim = this.acRef * 1.6, gq = pa > lim ? Math.sqrt(lim / pa) : 1;
          for (let k = 0; k < B; k++) { WL[k] = AL[k] * gq; WR[k] = AR[k] * gq; }
          break;
        }
        case 'exag': {   // exaggerate the spectral contour (CDP focus exag), loudness kept
          const g = 1 + a * 2; let mx = 1e-12, p0 = 0; for (let k = 0; k < B; k++) { mx = Math.max(mx, WL[k], WR[k]); p0 += WL[k] * WL[k] + WR[k] * WR[k]; }
          let p1 = 0; for (let k = 0; k < B; k++) { WL[k] = Math.pow(WL[k] / mx, g) * mx; WR[k] = Math.pow(WR[k] / mx, g) * mx; p1 += WL[k] * WL[k] + WR[k] * WR[k]; }
          const n = Math.sqrt(p0 / Math.max(1e-20, p1)); for (let k = 0; k < B; k++) { WL[k] *= n; WR[k] *= n; }
          break;
        }
        case 'layers': {   // tonal partials vs noise: 0 = noise only, 50% = as is, 1 = tonal only
          const gT = Math.min(1, 2 * a), gN = Math.min(1, 2 * (1 - a));
          let p0 = 0, p1 = 0; for (let k = 0; k < B; k++) { p0 += WL[k] * WL[k] + WR[k] * WR[k]; const r = reg[on + k], g = (r >= 0 || k < low) ? gT : gN; WL[k] *= g; WR[k] *= g; p1 += WL[k] * WL[k] + WR[k] * WR[k]; }
          zPartNorm(WL, WR, B, p0, p1);
          break;
        }
        case 'shift': case 'stretch': case 'lock': case 'tune': this.movePartials(op, s, f0, on); moved = true; break;
      }
    }
    return moved;
  }
  // move whole partials (each peak region together) to new frequencies: shift (Hz), stretch, lock to the note's harmonics, tune to the scale
  movePartials(op, s, fi, on) {
    const { N, H, B } = Z, WL = this.mL, WR = this.mR, WO = this.mO, TL = this.tL, TR = this.tR, TO = this.tO, TW = this.tW, reg = s.region, sr = s.sr, cx = this.cx || {};
    TL.fill(0); TR.fill(0); TO.fill(0); TW.fill(0);
    const fsrc = s.f0[fi] > 50 ? s.f0[fi] : 0, add = (op.a - 0.5) * 2 * 600, e = (op.a - 0.5) * 2 * 0.35, fref = fsrc || 110, fN = cx.fN || 110;
    if (op.t === 'tune') {   // the sample's own pitch, pulled toward the nearest scale note (B = glide)
      let tgt = 1; if (fsrc) { const p = 69 + 12 * Math.log2(fsrc / 440); tgt = Math.pow(2, (zSnapNote(p, cx.scale) - p) * op.a / 12); }
      this.tuneR += (tgt - this.tuneR) * Math.min(1, H / (sr * (0.005 + op.b * 0.3)));
    }
    const ratio = this.tuneR;
    for (let k = 0; k < B; k++) {
      const ml = WL[k], mr = WR[k], m = ml + mr; if (m < 1e-12) continue;
      const r = reg[on + k], pk = r >= 0 ? r : k, fp = Math.max(1, WO[pk] * sr / TWO_PI), fq = Math.max(0, WO[k] * sr / TWO_PI);
      let fn;
      if (op.t === 'shift') fn = fq + add;
      else if (op.t === 'stretch') fn = fq * (fref * Math.pow(fp / fref, 1 + e)) / fp;
      else if (op.t === 'lock') { const h = Math.max(1, Math.round(fp / fN)); fn = fq * (fp + (h * fN - fp) * op.a) / fp; }
      else fn = fq * ratio;
      if (!(fn > 0) || fn >= sr * 0.49) continue;
      const t = fn * N / sr, i = t | 0, w = t - i, o2 = TWO_PI * fn / sr;
      if (i < B) { TL[i] += ml * (1 - w); TR[i] += mr * (1 - w); TO[i] += o2 * m * (1 - w); TW[i] += m * (1 - w); }
      if (i + 1 < B) { TL[i + 1] += ml * w; TR[i + 1] += mr * w; TO[i + 1] += o2 * m * w; TW[i + 1] += m * w; }
    }
    for (let k = 0; k < B; k++) { WL[k] = TL[k]; WR[k] = TR[k]; WO[k] = TW[k] > 1e-12 ? TO[k] / TW[k] : TWO_PI * k / N; }
  }
}

/* ---------- Table oscillator: shapes or harmonic resynthesis of a sample ---------- */
var ZPHASES = (function () { const c = new Float32Array(Z.KMAX + 1), s = new Float32Array(Z.KMAX + 1); for (let k = 0; k <= Z.KMAX; k++) { const p = zHash(k * 7919 + 3) * TWO_PI; c[k] = Math.cos(p); s[k] = Math.sin(p); } return { c, s }; })();
class ZTable {
  constructor(seed) {
    const T = Z.TBL;
    this.tA = new Float32Array(T + 4); this.tB = new Float32Array(T + 4); this.cur = this.tA; this.prev = this.tB; this.wl = [];
    this.xf = 1; this.xfStep = 1 / 128; this.phase = zHash(seed * 13 + 1); this.key = ''; this.blk = 0; this.lastBuildS = -1e9;
    this.nola = new Float32Array(Z.N); this.nout = new Float32Array(Z.H); this.nidx = Z.H; this.rnd = new ZRand(seed * 97 + 5);
    this.grains = new ZGrains(); this.lastS = null; this.v = 0; this.seed = seed;
    this.ph0 = 0; this.incB = 0; this.xf0 = 1; this.fg = new Float64Array(8);
    this.hcr = new Float32Array(Z.KMAX + 2); this.hci = new Float32Array(Z.KMAX + 2); this.hK = 0; this.hf = 0;   // its own harmonics (a cross source reads these)
    this.wr = new Float32Array(1024); this.sxN = 0; this.sxT = 1; this.sxPh = 0;   // wrap times (sync master) + soft-sync crossfade   // fundamental guard (bass lock)
  }
  reset() { this.key = ''; this.blk = 0; this.lastBuildS = -1e9; this.xf = 1; this.nola.fill(0); this.nidx = Z.H - ((this.seed * 37) & 127); this.grains.reset(); this.lastS = null; this.cur.fill(0); this.prev.fill(0); this.fg.fill(0); }
  writeTable(proc, re, im) {
    const T = Z.TBL; proc.fft.transform(re, im, true);
    const t = this.cur; t[0] = re[T - 1]; for (let n = 0; n < T; n++) t[n + 1] = re[n]; t[T + 1] = re[0]; t[T + 2] = re[1]; t[T + 3] = re[2];
  }
  swap(steps) { const t = this.prev; this.prev = this.cur; this.cur = t; this.xf = 0; this.xfStep = 1 / steps; }
  buildShape(proc, pos, K, cfg, freq) {
    const T = Z.TBL, re = proc.tre, im = proc.tim, cr = proc.cr, ci = proc.ci;
    zShapeCoefs(pos, K, cr, ci, cfg); re.fill(0); im.fill(0);
    const sl = zSpecLanes(cfg); for (let l = 0; l < sl.length; l += 2) zSpecWarp(sl[l], sl[l + 1], cr, ci, K);
    for (let k = 1; k <= K; k++) { this.hcr[k] = cr[k]; this.hci[k] = ci[k]; } this.hK = K; this.hf = freq || 0;
    const X = proc.xSpec; if (X) for (const op of X.ops) zCrossSpec(op.t, op.a, op.b, cr, ci, K, freq, op.S);
    let pw = 0; for (let k = 1; k <= K; k++) pw += (cr[k] * cr[k] + ci[k] * ci[k]) * 0.5;
    const g = 0.3 / Math.sqrt(pw + 1e-12) * T / 2;   // guardrail: equal loudness across shapes
    for (let k = 1; k <= K; k++) { re[k] = cr[k] * g; im[k] = ci[k] * g; re[T - k] = re[k]; im[T - k] = -im[k]; }
    this.writeTable(proc, re, im);
  }
  buildSample(proc, s, posS, freq, cfg, K) {
    const T = Z.TBL, B = Z.B, re = proc.tre, im = proc.tim; re.fill(0); im.fill(0);
    let pe = zRemap(s, posS) / Z.H; pe = Math.min(s.F - 1.001, Math.max(0, pe));
    const f0i = Math.floor(pe), a = pe - f0i, o0 = f0i * B, o1 = o0 + B, env = s.envT;
    const f0e = s.f0[f0i] + (s.f0[f0i + 1] - s.f0[f0i]) * a;
    const ff = Math.pow(2, (cfg.formant || 0) / 12), binHz = s.sr / Z.N;
    const base = cfg.preserve ? freq : f0e;
    const comp = cfg.preserve ? Math.sqrt(Math.min(4, Math.max(0.25, freq / f0e))) : 1;
    const g = comp * (cfg.tone ?? 1) * T / 2, PC = ZPHASES.c, PS = ZPHASES.s;
    for (let k = 1; k <= K; k++) {
      const b = k * base / ff / binHz; if (b >= B - 2) break;
      const bi = Math.floor(b), bt = b - bi;
      const e0 = env[o0 + bi] + (env[o0 + bi + 1] - env[o0 + bi]) * bt, e1 = env[o1 + bi] + (env[o1 + bi + 1] - env[o1 + bi]) * bt;
      const amp = (e0 + (e1 - e0) * a) * g;
      re[k] = amp * PC[k]; im[k] = amp * PS[k]; re[T - k] = re[k]; im[T - k] = -im[k];
    }
    const sl = zSpecLanes(cfg);
    if (sl.length) for (let l = 0; l < sl.length; l += 2) zSpecWarp(sl[l], sl[l + 1], re, im, K);
    for (let k = 1; k <= K; k++) { this.hcr[k] = re[k]; this.hci[k] = im[k]; } this.hK = K; this.hf = freq;
    const X = proc.xSpec; if (X) for (const op of X.ops) zCrossSpec(op.t, op.a, op.b, re, im, K, freq, op.S);
    if (sl.length || X) for (let k = 1; k <= K; k++) { re[T - k] = re[k]; im[T - k] = -im[k]; }
    this.writeTable(proc, re, im);
  }
  noiseHop(proc, s, posS, cfg) {
    const { N, H, B, NB } = Z, re = proc.nre, im = proc.nim, bm = proc.bandMag;
    let pe = zRemap(s, posS) / H; pe = Math.min(s.F - 1.001, Math.max(0, pe));
    const f0i = Math.floor(pe), a = pe - f0i, e = s.envN, bp = s.bandPos, ff = Math.pow(2, (cfg.formant || 0) / 12), lvl = cfg.noise ?? 1;
    let mx = 0;
    for (let b = 0; b < NB; b++) { const m0 = e[f0i * NB + b], m1 = e[(f0i + 1) * NB + b]; bm[b] = (m0 + (m1 - m0) * a) * lvl; if (bm[b] > mx) mx = bm[b]; }
    if (mx < 2e-5 * N) { // silent stretch: skip the FFT, just let the overlap tail play out
      const o = this.nola; this.nout.set(o.subarray(0, H)); o.copyWithin(0, H); o.fill(0, N - H); return;
    }
    re.fill(0); im.fill(0);
    const rnd = this.rnd, inv = 1 / ff;
    for (let k = 1; k < B - 1; k++) {
      const src = Math.round(k * inv); if (src >= B) break;
      const bf = bp[src], bi = Math.min(NB - 2, bf | 0), bt = bf - bi;
      const m = bm[bi] + (bm[bi + 1] - bm[bi]) * bt;
      const j = (rnd.next() * 4096) | 0;
      re[k] = m * ZT[(j + 1024) & 4095]; im[k] = m * ZT[j]; re[N - k] = re[k]; im[N - k] = -im[k];
    }
    proc.fft.transform(re, im, true);
    const w = proc.win, sc = 1 / 1.5, o = this.nola;
    for (let n = 0; n < N; n++) o[n] += re[n] * w[n] * sc;
    this.nout.set(o.subarray(0, H)); o.copyWithin(0, H); o.fill(0, N - H);
  }
  // renders n samples of this oscillator into mono buffer out (pre-gain)
  render(proc, cfg, pos, jmp, n, freq, out, tonal, kFreq, share) {
    // two warp lanes; phase warps (bend / sync / squeeze / mirror) run here in lane order, shapers run after the oscillator
    const W = this.wl; W.length = 0;
    for (const [t, a0] of [[cfg.warp, cfg.warpAmt], [cfg.warp2, cfg.warpAmt2]]) { const a = a0 || 0; if (ZPHASEW[t] && a > 0.0005) W.push({ t, a, e: Math.exp(a * 2.5), r: 1 + a * 7, m: 0.5 - a * 0.45 }); }
    // guardrail: phase warps speed the read up, so the table carries fewer harmonics (stays alias-free); lanes multiply
    let fac = 1; for (const L of W) fac *= L.t === 'bend' ? L.e : L.t === 'sync' ? L.r : L.t === 'squeeze' ? 0.5 / L.m : 2;
    const wa = W.length ? 1 : 0;
    const FM = proc.xFM, SY = proc.xSync, XK = proc.xSpec ? proc.xSpec.key : '';
    // guardrail: FM sidebands need headroom, so the table carries fewer harmonics while FM is on
    const T = Z.TBL, K = Math.max(1, Math.min(proc.eco ? 160 : Z.KMAX, Math.floor((0.45 * ZSR - (FM ? FM.res : 0)) / ((kFreq || freq) * fac))));
    let s = null;
    if (share) { /* reads the owner's table: no build */ }
    else if (cfg.mode === 'sample') {
      s = proc.samples[cfg.sample];
      if (!s) { out.fill(0, 0, n); return; }
      const posS = pos[0] * (s.len - 1);
      const key = K + '|' + (cfg.formant || 0) + '|' + cfg.preserve + '|' + (cfg.tone ?? 1) + '|' + Math.round(freq * 100) + '|' + cfg.sample + zSpecKey(cfg) + XK;
      const moved = Math.abs(posS - this.lastBuildS) > 0.5;
      if (this.key !== key || (moved && ((this.blk + this.seed) & 3) === 0)) {
        const first = this.key === '';
        this.swap(first ? 1 : 512); this.buildSample(proc, s, posS, freq, cfg, K); this.key = key; this.lastBuildS = posS;
        if (first) this.xf = 1;
      }
      this.blk++;
      // transient layer on forward crossings
      const endS = pos[n - 1] * (s.len - 1);
      if (this.lastS === null) this.lastS = posS - 1;
      let jumped = false; for (let i = 0; i < n; i++) if (jmp[i]) { jumped = true; break; }
      if (!tonal && (cfg.trans ?? 1) > 0 && !jumped && endS > this.lastS) this.grains.fire(s, this.lastS, endS, 0, cfg.trans ?? 1, proc.led);
      this.lastS = endS;
    } else {
      const p = pos[0], key = 's' + Math.round(p * 2000) + '|' + K + '|' + (cfg._lk || '') + zSpecKey(cfg) + XK;
      if (this.key !== key) { const first = this.key === ''; this.swap(first ? 1 : 128); this.buildShape(proc, p, K, cfg, freq); this.key = key; if (first) this.xf = 1; }
    }
    const A = share ? share.cur : this.cur, Bt = share ? share.prev : this.prev, inc = freq / ZSR;
    let xf = share ? share.xf0 : this.xf; const xfS = share ? share.xfStep : this.xfStep; this.xf0 = xf;
    this.ph0 = this.phase; this.incB = inc;
    const useNoise = s && !tonal && (cfg.noise ?? 1) > 0, useGr = s && !tonal;
    const fmB = FM ? FM.buf : null, fmD = FM ? FM.d : 0, syW = SY ? SY.wr : null, wr = this.wr;
    for (let i = 0; i < n; i++) {
      wr[i] = -1;
      if (syW && syW[i] >= 0 && this.phase >= SY.win) {   // amount = sync window: 100% resets every cycle, lower only resets late in the carrier's cycle   // hard sync: restart with the master, crossfading from where we were (soft = fewer clicks / less aliasing)
        this.sxPh = this.phase; this.sxT = this.sxN = SY.soft; this.phase = Math.min(0.999, syW[i] * inc);
      }
      let ph = this.phase, g = 1, ph2 = -1, wm = 0;
      if (fmB) { ph += fmD * fmB[i]; ph -= Math.floor(ph); }
      if (wa > 0) for (let l = 0; l < W.length; l++) {
        const L = W[l];
        if (L.t === 'bend') { ph = Math.pow(ph, L.e); if (ph2 >= 0) ph2 = Math.pow(ph2, L.e); }
        else if (L.t === 'sync') { let q = ph * L.r; ph = q - Math.floor(q); if (ph2 >= 0) { q = ph2 * L.r; ph2 = q - Math.floor(q); } if (this.phase > 0.97) g = (1 - this.phase) / 0.03; }
        else if (L.t === 'squeeze') { const m = L.m; ph = ph < m ? 0.5 * ph / m : 0.5 + 0.5 * (ph - m) / (1 - m); if (ph2 >= 0) ph2 = ph2 < m ? 0.5 * ph2 / m : 0.5 + 0.5 * (ph2 - m) / (1 - m); }
        else if (ph2 < 0) { ph2 = ph < 0.5 ? 2 * ph : 2 - 2 * ph; wm = L.a; }
        else wm = Math.max(wm, L.a);
      }
      const x = Math.min(T - 1e-6, ph * T), j = Math.floor(x), t = x - j;
      const ca = this._c(A, j, t), cb = xf < 1 ? this._c(Bt, j, t) : 0;
      let v = cb + (ca - cb) * xf;
      if (ph2 >= 0) { const x2 = Math.min(T - 1e-6, ph2 * T), j2 = Math.floor(x2), t2 = x2 - j2; const m2 = this._c(A, j2, t2), n2 = xf < 1 ? this._c(Bt, j2, t2) : 0; v = v * (1 - wm) + (n2 + (m2 - n2) * xf) * wm; }
      v *= g;
      if (this.sxN > 0) { const xo = Math.min(T - 1e-6, this.sxPh * T), jo = Math.floor(xo), w = this.sxN / this.sxT; v = v * (1 - w) + this._c(A, jo, xo - jo) * w; this.sxPh += inc; if (this.sxPh >= 1) this.sxPh -= 1; this.sxN--; }
      if (xf < 1) { xf += xfS; if (xf > 1) xf = 1; }
      this.phase += inc; if (this.phase >= 1) { this.phase -= 1; wr[i] = this.phase / inc; }
      if (useNoise) {
        if (this.nidx >= Z.H) { this.noiseHop(proc, s, pos[i] * (s.len - 1), cfg); this.nidx = 0; }
        v += this.nout[this.nidx++];
      }
      if (useGr) { this.grains.tick(s); v += 0.5 * (this.grains.l + this.grains.r); }
      out[i] = v;
    }
    if (!share) this.xf = xf;
  }
  _c(t, j, f) { // cubic read, table stored with 1-sample guard at the front
    const xm = t[j], x0 = t[j + 1], x1 = t[j + 2], x2 = t[j + 3];
    const c1 = 0.5 * (x1 - xm), c2 = xm - 2.5 * x0 + 2 * x1 - 0.5 * x2, c3 = 0.5 * (x2 - xm) + 1.5 * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
  }
}

/* ---------- filters ---------- */
// vowel grid: rows close / mid / open, columns front / central / back. [F1..F4], [amps dB]
var ZVOWELS = [
  [{ f: [270, 2290, 3010, 3500], a: [0, -20, -25, -30] }, { f: [320, 1650, 2500, 3500], a: [0, -14, -24, -30] }, { f: [300, 870, 2240, 3200], a: [0, -12, -30, -40] }],
  [{ f: [400, 2000, 2600, 3400], a: [0, -15, -20, -28] }, { f: [500, 1500, 2500, 3500], a: [0, -10, -20, -28] }, { f: [450, 800, 2600, 3300], a: [0, -9, -28, -36] }],
  [{ f: [750, 1750, 2450, 3400], a: [0, -8, -20, -28] }, { f: [780, 1300, 2500, 3400], a: [0, -6, -24, -30] }, { f: [730, 1090, 2440, 3400], a: [0, -5, -28, -33] }]
];
var ZVOWEL_BW = [80, 90, 120, 150];
var ZVOWEL_IPA = [['i', 'ɨ', 'u'], ['e', 'ə', 'o'], ['æ', 'a', 'ɑ']];
// formant freqs/amps for front(0)–back(1), close(0)–open(1); out = {f:[4], g:[4]}
function zVowel(vf, vo, out) {
  vf = Math.min(1, Math.max(0, vf || 0)) * 2; vo = Math.min(1, Math.max(0, vo || 0)) * 2;
  const c = Math.min(1, Math.floor(vf)), r = Math.min(1, Math.floor(vo)), tx = vf - c, ty = vo - r;
  const A = ZVOWELS[r][c], B = ZVOWELS[r][c + 1], C = ZVOWELS[r + 1][c], D = ZVOWELS[r + 1][c + 1];
  for (let i = 0; i < 4; i++) {
    const lf = (q) => Math.log(q.f[i]), f = Math.exp((lf(A) * (1 - tx) + lf(B) * tx) * (1 - ty) + (lf(C) * (1 - tx) + lf(D) * tx) * ty);
    const a = (A.a[i] * (1 - tx) + B.a[i] * tx) * (1 - ty) + (C.a[i] * (1 - tx) + D.a[i] * tx) * ty;
    out.f[i] = f; out.g[i] = Math.pow(10, a / 20);
  }
  return out;
}
// filter warp lane: one per filter, the menu depends on the filter type (type-aware)
var ZFWARPS = {
  analog: ['split', 'ripple', 'tilt', 'mirror', 'fold', 'asym', 'rect', 'crush', 'grit', 'fm', 'ping', 'follow', 'drift'],
  comb: ['stretch', 'split', 'fold', 'asym', 'rect', 'crush', 'grit', 'fm', 'ping', 'follow', 'drift'],
  odd: ['stretch', 'split', 'fm', 'drift'], even: ['stretch', 'split', 'fm', 'drift'], nth: ['stretch', 'split', 'fm', 'drift'],
  tilt: ['fm', 'follow', 'drift'], spread: ['follow', 'drift'],
  formant: ['breath', 'nasal', 'round', 'rhotic', 'pharyng', 'creak', 'jitter', 'follow', 'drift']
};
function zFWarpList(type) { return ZFWARPS[type] || ZFWARPS[ZFTYPES[type]] || []; }
function zFWarp(F) { const w = F.warp; return w && w !== 'none' && zFWarpList(F.type).indexOf(w) >= 0 ? w : ''; }
// loop warps reshape the resonance feedback. k precomputed per block.
function zLoopFn(t, a) {
  if (t === 'fold') { const k = 1 + a * 5; return x => (1 - a) * x + a * Math.sin(x * k) / k; }
  if (t === 'asym') { const gC = 1 + 0.15 * a; return x => (x >= 0 ? x : x * (1 - 0.75 * a)) * gC; }
  if (t === 'rect') { const k = 1 - 1.5 * a, gC = 1 + 0.2 * a; return x => (x >= 0 ? x : x * k) * gC; }   // guardrail: stops short of full rectification, which turns the feedback positive and runs away
  if (t === 'crush') { const q = Math.pow(2, 7 - 4 * a), b = a * 0.75; return x => (1 - b) * x + b * Math.round(x * q) / q; }
  return null;
}
// vowel modifications languages make outside the front/back × close/open chart. f = [F1..F4] (in place), returns bandwidth factor for F1
function zFormantMod(t, a, f) {
  if (!a) return 1;
  if (t === 'round') { f[0] *= 1 - 0.06 * a; f[1] *= 1 - 0.28 * a; f[2] *= 1 - 0.14 * a; f[3] *= 1 - 0.07 * a; }          // lip rounding lengthens the tract: ü, ö
  else if (t === 'rhotic') { const tg = Math.max(f[1] + 250, 1550); f[2] += (tg - f[2]) * a; f[1] = f[1] + (Math.min(f[1], 1350) - f[1]) * a * 0.5; f[3] *= 1 - 0.12 * a; }   // r-colouring: F3 drops right onto F2 (the American ɚ)   // r-colouring drops F3 toward F2
  else if (t === 'pharyng') { f[0] = Math.min(1100, f[0] * (1 + 0.38 * a)); f[1] *= 1 - 0.24 * a; }   // tongue root pulled back: F1 up, F2 down
  else if (t === 'nasal') { f[0] *= 1 + 0.12 * a; f[1] *= 1 - 0.05 * a; return 1 + 1.8 * a; }                                                      // nasal coupling damps F1
  else if (t === 'breath') return 1 + 1.2 * a;                                                     // open glottis widens F1
  return 1;
}
var ZLADC = 6;
var ZFTYPES = { svf: 'analog', ladder: 'analog', diode: 'analog', ms20: 'analog', odd: 'harm', even: 'harm', nth: 'harm', comb: 'harm', tilt: 'harm', spread: 'harm', formant: 'formant' };
class ZFilter {
  constructor() {
    this.s = new Float32Array(32);           // generic per-channel states (16 per channel)
    this.ring = null; this.w = 0;            // delay lines for harmonic filters
    this.ap = new Float32Array(48);          // allpass states (spread)
    this.ri = 1e-6; this.ro = 1e-6; this.g0 = -1; this.type = '';
    this.vow = { f: [0, 0, 0, 0], g: [0, 0, 0, 0] };
    this.s2 = new Float32Array(32); this.bq = new Float32Array(16); this.age = 0; this.rs = 12345; this.fol = 0; this.dr = 0; this.drT = 0; this.drN = 0; this.fmPh = 0; this.jit = new Float32Array(8); this.ck = 0; this.ckJ = 1; this.ckN = 1; this.fOut = 0; this.lastMul = 1;
  }
  reset() { this.s.fill(0); this.s2.fill(0); this.bq.fill(0); this.ap.fill(0); if (this.ring) this.ring.fill(0); this.ri = 1e-6; this.ro = 1e-6; this.g0 = -1; this.age = 0; this.fol = 0; this.dr = 0; this.fmPh = 0; this.jit.fill(0); this.lastMul = 1; }
  rnd() { this.rs = (this.rs * 1664525 + 1013904223) >>> 0; return this.rs / 4294967296; }
  // motion helpers (per block): follow = input level, drift = slow random wander (−1..1)
  motion(wt, wa, rin, n) {
    if (wt === 'follow') { const e = Math.min(1, Math.sqrt(rin / (2 * n)) * 3.2); this.fol += (e - this.fol) * (e > this.fol ? 0.45 : 0.06); }
    if (wt === 'drift') { this.drN -= n; if (this.drN <= 0) { this.drT = this.rnd() * 2 - 1; this.drN = ZSR * (0.25 + this.rnd() * 0.5); } this.dr += (this.drT - this.dr) * (1 - Math.exp(-n / (0.35 * ZSR))); }
  }
  // processes stereo buffers in place. F: slot params, f0: voice pitch (Hz), note: midi note
  process(F, L, R, n, f0, note) {
    if (F.type !== this.type) { this.reset(); this.type = F.type; }
    const fam = ZFTYPES[F.type] || 'analog', mix = F.mix ?? 1;
    const wt = zFWarp(F), wa = wt ? Math.min(1, Math.max(0, F.wamt ?? 0.5)) : 0;
    const tmpL = ZFilter.tL, tmpR = ZFilter.tR;
    tmpL.set(L.subarray(0, n)); tmpR.set(R.subarray(0, n));   // keep dry
    let rin = 0;
    for (let i = 0; i < n; i++) rin += L[i] * L[i] + R[i] * R[i];
    if (wa) this.motion(wt, wa, rin, n);
    // ping: a struck resonance at each note start
    if (wt === 'ping' && wa && this.age === 0) { L[0] += wa * 0.8; R[0] += wa * 0.8; }
    if (fam === 'analog') this.analog(F, L, R, n, note, wt, wa, f0);
    else if (fam === 'formant') this.formant(F, L, R, n, f0, wt, wa);
    else this.harm(F, L, R, n, f0, wt, wa);
    this.age += n;
    // guardrail: partial level-matching (keeps sweeps audible, tames resonance spikes) + soft ceiling
    let rout = 0; for (let i = 0; i < n; i++) rout += L[i] * L[i] + R[i] * R[i];
    const k = 1 - Math.exp(-n / (0.15 * ZSR)); this.ri += (rin / n - this.ri) * k; this.ro += (rout / n - this.ro) * k;
    const target = Math.min(2, Math.max(0.5, Math.pow(this.ri / (this.ro + 1e-12), 0.25)));
    const g1 = this.g0 < 0 ? target : this.g0;
    for (let i = 0; i < n; i++) {
      const g = g1 + (target - g1) * (i + 1) / n;
      let l = L[i] * g, r = R[i] * g;
      if (l > 1.5 || l < -1.5) l = Math.tanh(l / 1.5) * 1.5; if (r > 1.5 || r < -1.5) r = Math.tanh(r / 1.5) * 1.5;
      L[i] = tmpL[i] + (l - tmpL[i]) * mix; R[i] = tmpR[i] + (r - tmpR[i]) * mix;
    }
    this.g0 = target;
  }
  // per-sample cutoff multiplier for motion warps (fm / follow / drift); returns null when the cutoff is static
  cutMul(wt, wa, f0, n) {
    if (!wa || (wt !== 'fm' && wt !== 'follow' && wt !== 'drift')) return null;
    const M = ZFilter.mul;
    if (wt === 'fm') {   // guardrail: depth shrinks on low notes so the sidebands never turn to mud
      const dep = wa * 1.6 * Math.min(1, Math.sqrt(Math.max(20, f0) / 160)), inc = Math.min(0.45, Math.max(20, f0) / ZSR) * TWO_PI;
      for (let i = 0; i < n; i++) { this.fmPh += inc; if (this.fmPh > TWO_PI) this.fmPh -= TWO_PI; M[i] = Math.pow(2, dep * Math.sin(this.fmPh)); }
    } else {
      const tgt = wt === 'follow' ? Math.pow(2, wa * 4 * this.fol) : Math.pow(2, wa * 0.75 * this.dr), a = this.lastMul;
      for (let i = 0; i < n; i++) M[i] = a + (tgt - a) * (i + 1) / n; this.lastMul = tgt;
    }
    return M;
  }
  analog(F, L, R, n, note, wt, wa, f0) {
    let kt = F.key || 0; if (F._bl) kt += (1 - kt) * Math.min(1, Math.max(0, (48 - note) / 12));   // bass lock: full key tracking below C2
    let fc = Math.min(0.45 * ZSR, Math.max(15, F.cutoff * Math.pow(2, kt * (note - 60) / 12)));
    if (F._bl && f0 < 140 && (F.res || 0) > 0.25) {   // bass lock: resonance leans onto the nearest harmonic of the note
      const sAmt = Math.min(1, (F.res - 0.25) / 0.45) * Math.min(1, (140 - f0) / 40), h = fc / f0;
      if (h >= 1 && h < 32) { const fl = Math.floor(h), fr = h - fl; fc = (fl + fr - sAmt * Math.sin(TWO_PI * fr) / TWO_PI) * f0; }
    }
    const M = this.cutMul(wt, wa, f0, n);
    if (wt === 'split' && wa) {    // two peaks spreading apart around the cutoff
      const sL = ZFilter.sL, sR = ZFilter.sR; sL.set(L.subarray(0, n)); sR.set(R.subarray(0, n));
      const sp = Math.pow(2, wa * 1.25);
      this.analogCore(F, L, R, n, fc / sp, this.s, '', 0, null);
      this.analogCore(F, sL, sR, n, Math.min(0.45 * ZSR, fc * sp), this.s2, '', 0, null);
      for (let i = 0; i < n; i++) { L[i] = (L[i] + sL[i]) * 0.62; R[i] = (R[i] + sR[i]) * 0.62; }
      return;
    }
    let res = F.res;
    if (wt === 'ping' && wa) res = res + (0.985 - res) * wa * Math.exp(-this.age / ((0.06 + 0.4 * wa) * ZSR));
    this.analogCore(F, L, R, n, fc, this.s, wt, wa, M, res);
    if (wt === 'ripple' && wa) {   // extra resonant bumps around the cutoff — glassy, phaser-like
      const cs = [zBq('peak', fc * 1.45, 4, wa * 9), zBq('peak', fc * 2.15, 5, wa * 7), zBq('peak', fc * 0.66, 4, wa * 6)];
      zBqRun(cs, this.bq, 0, L, n); zBqRun(cs, this.bq, 6, R, n);
    } else if (wt === 'tilt' && wa) {   // tips the curve up past the cutoff (brighter) without moving it
      const kk = 1 - Math.exp(-TWO_PI * Math.min(0.45 * ZSR, fc) / ZSR), s = this.s;
      for (let c = 0; c < 2; c++) { const X = c ? R : L, o = c * 16 + 10; let lp = s[o]; for (let i = 0; i < n; i++) { const x = X[i]; lp += (x - lp) * kk; X[i] = lp * (1 - 0.55 * wa) + (x - lp) * (1 + 1.6 * wa); } s[o] = lp; }
    }
  }
  analogCore(F, L, R, n, fc, s, wt, wa, M, resIn) {
    const loop = zLoopFn(wt, wa), grit = wt === 'grit' ? wa : 0, mir = wt === 'mirror' ? wa : 0, dcK = 1 - Math.exp(-TWO_PI * 12 / ZSR);
    // guardrail: reshaping the resonance loop gets a slightly lower resonance ceiling, so it can't run away
    let res = Math.min(1, Math.max(0, resIn ?? F.res)); if (loop || grit) res *= 1 - 0.07 * wa;
    const g0 = Math.tan(Math.PI * fc / ZSR), gMax = Math.tan(Math.PI * 0.45), drive = F.drive || 0, m = Math.min(2.999, Math.max(0, (F.morph || 0) * 3));
    const dg = 1 + drive * 5;
    // morph weights: LP -> BP -> HP -> Notch; mirror blends in the flipped response (LP <-> HP)
    const seg = Math.floor(m), t = m - seg, w = [0, 0, 0, 0]; w[seg] = 1 - t; w[seg + 1] = t;
    const w0 = w[0] * (1 - mir) + w[2] * mir, w1 = w[1], w2 = w[2] * (1 - mir) + w[0] * mir, w3 = w[3];
    const sat = x => x / (1 + Math.abs(x) * 0.25);
    if (F.type === 'svf' || F.type === 'ms20') {
      const ms = F.type === 'ms20', hiT = 1 - 0.45 * Math.min(1, Math.max(0, Math.log2(fc / 5000) / 2)), rr = res * hiT, k = ms ? 2 - rr * 2.05 : 2 - rr * 1.98;   // guardrail: resonance tapers above ~5 kHz (no piercing whistle)
      const oc = loop ? ({ rect: 1 + 0.55 * wa, crush: 1 + 0.45 * wa, asym: 1 + 0.3 * wa }[wt] || 1) : 1;   // the SVF loses some body when its loop is reshaped: make it back up
      let a1 = 1 / (1 + g0 * (g0 + k)), a2 = g0 * a1, a3 = g0 * a2;
      for (let c = 0; c < 2; c++) {
        const X = c ? R : L, o = c * 16; let ic1 = s[o], ic2 = s[o + 1], dc = s[o + 6];
        for (let i = 0; i < n; i++) {
          if (M) { const g = Math.min(gMax, g0 * M[i]); a1 = 1 / (1 + g * (g + k)); a2 = g * a1; a3 = g * a2; }
          let x = X[i] * dg; x = drive > 0 ? Math.tanh(x) / Math.min(dg, 1 + drive * 2.2) : x;
          const v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
          ic1 = 2 * v1 - ic1; ic2 = 2 * v2 - ic2;
          if (ms) ic1 = Math.max(-1.6, Math.min(1.6, ic1 - 0.1 * ic1 * ic1 * ic1)); else ic1 = sat(ic1) * 1.0 + (ic1 - sat(ic1)) * 0.75;
          if (loop) { const lw = loop(ic1); dc += (lw - ic1 - dc) * dcK; ic1 = Math.max(-2, Math.min(2, lw - dc)); }
          if (grit) ic1 *= 1 + grit * 0.5 * (this.rnd() - 0.5);
          const lp = v2, bp = v1, hp = x - k * v1 - v2;
          X[i] = (w0 * lp + w1 * bp + w2 * hp + w3 * (lp + hp)) * oc;
        }
        s[o] = ic1; s[o + 1] = ic2; s[o + 6] = dc;
      }
    } else {
      // guardrail: the ladder's feedback arrives one sample late, which makes it ring harder (and self-oscillate) as the cutoff rises —
      // the feedback is scaled back with the cutoff, and above ~5 kHz the resonance is tapered so it can't whistle like tinnitus
      const fr = Math.min(0.45, fc / ZSR), hiT = 1 - 0.5 * Math.min(1, Math.max(0, Math.log2(fc / 5000) / 2)), diode = F.type === 'diode', kq = res * (diode ? 3.3 : 3.9) * hiT / (1 + ZLADC * fr), comp = 1 + kq * 0.45;
      const fb = diode ? (x) => Math.tanh(x + 0.15) - Math.tanh(0.15) : (x) => Math.tanh(x);
      // guardrail (bass clarity): the resonance feedback eats the passband — give the low end back in full up to res 0.5,
      // then less and less, so high resonance keeps the classic thinning
      const lpK = (1 + kq * (1 - 0.45 * Math.max(0, (res - 0.5) / 0.5))) / 0.9 / (comp * 1.1);
      let G = g0 / (1 + g0);
      for (let c = 0; c < 2; c++) {
        const X = c ? R : L, o = c * 16; let s1 = s[o], s2 = s[o + 1], s3 = s[o + 2], s4 = s[o + 3], y4p = s[o + 4], dc = s[o + 6];
        for (let i = 0; i < n; i++) {
          if (M) { const g = Math.min(gMax, g0 * M[i]); G = g / (1 + g); }
          let fy = y4p; if (loop) { const lw = loop(fy); dc += (lw - fy - dc) * dcK; fy = lw - dc; } if (grit) fy *= 1 + grit * 0.5 * (this.rnd() - 0.5);
          const u = Math.tanh(X[i] * dg * 0.9 - fb(kq * fy));
          let v = (u - s1) * G, y1 = v + s1; s1 = y1 + v;
          v = (y1 - s2) * G; const y2 = v + s2; s2 = y2 + v;
          v = (y2 - s3) * G; const y3 = v + s3; s3 = y3 + v;
          v = (y3 - s4) * G; const y4 = v + s4; s4 = y4 + v; y4p = y4;
          const lp = diode ? y3 : y4, bp = 4 * y2 - 8 * y3 + 4 * y4, hp = u - 4 * y1 + 6 * y2 - 4 * y3 + y4;
          X[i] = (w0 * lp * lpK + w1 * bp * 0.7 + w2 * hp + w3 * (lp * lpK + hp)) * comp / (drive > 0 ? Math.min(dg, 1 + drive * 1.5) : 1) * 1.1;
        }
        s[o] = s1; s[o + 1] = s2; s[o + 2] = s3; s[o + 3] = s4; s[o + 4] = y4p; s[o + 6] = dc;
      }
    }
  }
  harm(F, L, R, n, f0, wt, wa) {
    const RN = 4096;
    if (!this.ring) { this.ring = new Float32Array(RN * 2); this.w = 0; }
    const ty = F.type, s = this.s;
    if (ty === 'tilt') {
      const M = this.cutMul(wt, wa, f0, n);
      const fc = Math.min(0.45 * ZSR, Math.max(30, F.cutoff)), kk0 = 1 - Math.exp(-TWO_PI * fc / ZSR);
      let tl = (F.morph - 0.5) * 2; if (wt === 'follow') tl = Math.min(1, tl + wa * 1.6 * this.fol);    // brightens as it gets louder
      for (let c = 0; c < 2; c++) { const X = c ? R : L, o = c * 16; let lp = s[o]; for (let i = 0; i < n; i++) { const kk = M ? Math.min(0.95, kk0 * M[i]) : kk0, x = X[i]; lp += (x - lp) * kk; const hp = x - lp; X[i] = lp * (1 - tl * 0.9) + hp * (1 + tl * 0.9); } s[o] = lp; }
      return;
    }
    if (ty === 'spread') {
      let mo = F.morph || 0; if (wt === 'follow') mo = Math.min(1, mo + wa * this.fol); else if (wt === 'drift') mo = Math.min(1, Math.max(0, mo + wa * 0.35 * this.dr));
      const a = -0.25 - mo * 0.7, ap = this.ap, N = 16;
      for (let c = 0; c < 2; c++) { const X = c ? R : L, o = c * 24; for (let i = 0; i < n; i++) { let x = X[i]; for (let j = 0; j < N; j++) { const z = ap[o + j]; const y = a * x + z; ap[o + j] = x - a * y; x = y; } X[i] = x; } }
      return;
    }
    // stretch: an allpass chain in the delayed path makes the delay shorter for high partials, so they go sharp (bell / piano)
    const stc = wt === 'stretch' ? -0.72 * wa : 0, apD = stc ? 4 * (1 - stc) / (1 + stc) : 0, ap = this.ap;
    let T = Math.min(RN - 4, Math.max(2, ZSR / Math.max(20, f0)));
    if (wt === 'drift') T *= Math.pow(2, -wa * 0.025 * this.dr);           // ±~30 cents of wander
    const Tc = Math.max(2, T - Math.min(apD, T * 0.5));                    // compensate the allpass delay so it stays in tune
    const fmD = wt === 'fm' ? wa * 0.1 * Math.min(1, Math.sqrt(Math.max(20, f0) / 160)) : 0, fmInc = Math.min(0.45, Math.max(20, f0) / ZSR) * TWO_PI;
    const spl = wt === 'split' ? 1 + wa * 0.035 : 0;
    const read = (c, d) => { let p = this.w - d; p = ((p % RN) + RN) % RN; const i = Math.floor(p), t = p - i, a = ring[c * RN + i], b = ring[c * RN + ((i + 1) & (RN - 1))]; return a + (b - a) * t; };
    const allp = (c, x) => { const o = c * 24; for (let j = 0; j < 4; j++) { const z = ap[o + j], y = stc * x + z; ap[o + j] = x - stc * y; x = y; } return x; };
    const ring = this.ring;
    const nth = Math.max(2, Math.round(F.n || 3)), ratio = Math.max(0.25, F.ratio || 1);
    let fbk = Math.max(-0.97, Math.min(0.97, ((F.res ?? 0.5) - 0.5) * 2 * 0.97));
    if (wt === 'follow') fbk = Math.sign(fbk || 1) * Math.min(0.97, Math.abs(fbk) + (0.97 - Math.abs(fbk)) * wa * this.fol);
    if (wt === 'ping' && wa) fbk = Math.sign(fbk || 1) * Math.min(0.985, Math.abs(fbk) + (0.985 - Math.abs(fbk)) * wa * Math.exp(-this.age / ((0.08 + 0.5 * wa) * ZSR)));
    const loop = zLoopFn(wt, wa), grit = wt === 'grit' ? wa : 0, dcK = 1 - Math.exp(-TWO_PI * 12 / ZSR);
    if (loop || grit) fbk *= 1 - 0.05 * wa;                                // guardrail: a bit less feedback when the loop is reshaped
    const damp = 1 - Math.exp(-TWO_PI * Math.min(0.45 * ZSR, Math.max(200, F.cutoff || 8000)) / ZSR);
    for (let i = 0; i < n; i++) {
      let Ti = Tc; if (fmD) { this.fmPh += fmInc; if (this.fmPh > TWO_PI) this.fmPh -= TWO_PI; Ti = Tc * (1 + fmD * Math.sin(this.fmPh)); }
      for (let c = 0; c < 2; c++) {
        const X = c ? R : L, x = X[i]; let y;
        if (ty === 'comb') { // feedback comb tuned to the note (× ratio), damped
          let d = read(c, Ti / ratio); if (stc) d = allp(c, d);
          const o = c * 16; s[o] += (d - s[o]) * damp; let fv = s[o];
          if (loop) { const lw = loop(fv); s[o + 6] += (lw - fv - s[o + 6]) * dcK; fv = lw - s[o + 6]; } if (grit) fv *= 1 + grit * 0.6 * (this.rnd() - 0.5);
          y = x + fbk * fv; if (spl) y += 0.5 * fbk * read(c, Ti * spl / ratio);
          y *= (1 - Math.abs(fbk) * 0.6);
          ring[c * RN + this.w] = Math.max(-2, Math.min(2, x + fbk * fv)); X[i] = y; continue;
        }
        let dsum;
        if (ty === 'nth') { dsum = 0; for (let k = 1; k < nth; k++) dsum += read(c, k * Ti / nth); if (spl) { let d2 = 0; for (let k = 1; k < nth; k++) d2 += read(c, k * Ti * spl / nth); dsum = (dsum + d2) * 0.5; } }
        else { dsum = read(c, Ti / 2); if (spl) dsum = (dsum + read(c, Ti * spl / 2)) * 0.5; }
        if (stc) dsum = allp(c, dsum);
        if (ty === 'odd') y = 0.5 * (x - dsum); else if (ty === 'even') y = 0.5 * (x + dsum); else y = (x + dsum) / nth;
        ring[c * RN + this.w] = x; X[i] = y;
      }
      this.w = (this.w + 1) & (RN - 1);
    }
  }
  // formant filter: a Klatt-style CASCADE of resonators (the speech-synthesis structure). Unlike a parallel band-pass bank, a
  // cascade keeps the formants' natural relative levels, so front vowels keep their bright F2/F3 and the vowel modifiers are audible.
  // Nasal = a real nasal pole-zero pair; rhotic pulls F3 down onto F2; F5 adds presence.
  formant(F, L, R, n, f0, wt, wa) {
    let vf = F.vf ?? 0.3, vo = F.vo ?? 0.5;
    if (wt === 'follow') vo = Math.min(1, vo + wa * 0.7 * this.fol);
    if (wt === 'drift') { vf = Math.min(1, Math.max(0, vf + wa * 0.22 * this.dr)); vo = Math.min(1, Math.max(0, vo + wa * 0.15 * Math.sin(this.dr * 2.3))); }
    const v = zVowel(vf, vo, this.vow), size = Math.pow(2, (F.size || 0) * 0.5), wid = Math.pow(2, ((F.res ?? 0.5) - 0.5) * -2), s = this.s, s2 = this.s2;
    const ff = ZFilter.ff; for (let j = 0; j < 4; j++) ff[j] = v.f[j] * size; ff[4] = 4300 * size;
    const bw1 = zFormantMod(wt, wa, ff);
    if (wt === 'jitter' && wa) { const J = this.jit; for (let j = 0; j < 4; j++) { J[j + 4] += ((this.rnd() * 2 - 1) - J[j + 4]) * 0.08; J[j] += (J[j + 4] - J[j]) * 0.15; ff[j] *= 1 + J[j] * wa * 0.07; } }
    const co = ZFilter.co, BW = [70, 95, 140, 200, 260], T = 1 / ZSR;
    for (let j = 0; j < 5; j++) {
      let f = ff[j]; if (j === 0) f = Math.max(f, f0 * 1.1);
      f = Math.min(0.42 * ZSR, Math.max(60, f));
      let bw = BW[j] * wid * (j === 0 ? bw1 : 1); bw = Math.sqrt(bw * bw + (0.35 * f0) ** 2);   // widen with pitch: no whistling on high notes
      const C = -Math.exp(-TWO_PI * bw * T), B = 2 * Math.exp(-Math.PI * bw * T) * Math.cos(TWO_PI * f * T), A = 1 - B - C;
      co[j * 3] = A; co[j * 3 + 1] = B; co[j * 3 + 2] = C;
    }
    // nasal pole-zero pair (Klatt): pole fixed ~270 Hz, zero slides up with the amount (equal = no effect); F1 widens, F2 dims a little
    const nas = wt === 'nasal' ? wa : 0;
    let nA = 1, nB = 0, nC = 0, zA = 1, zB = 0, zC = 0;
    if (nas) {
      const fp = 270, fz = 270 + 260 * nas, bp = 90, bz = 90;
      nC = -Math.exp(-TWO_PI * bp * T); nB = 2 * Math.exp(-Math.PI * bp * T) * Math.cos(TWO_PI * fp * T); nA = 1 - nB - nC;
      const C2 = -Math.exp(-TWO_PI * bz * T), B2 = 2 * Math.exp(-Math.PI * bz * T) * Math.cos(TWO_PI * fz * T), A2 = 1 - B2 - C2;
      zA = 1 / A2; zB = -B2 / A2; zC = -C2 / A2;
    }
    // guardrail: level-match every vowel — the cascade's power for a saw-like input at this pitch (harmonics 1/k) is
    // worked out from its own response, and the output is scaled to match the input's
    let pin = 0, pout = 0; const hz0 = Math.max(30, f0), kMax = Math.min(80, Math.floor(9000 / hz0));
    for (let k = 1; k <= kMax; k++) {
      const w = TWO_PI * hz0 * k * T, c1 = Math.cos(w), s1 = Math.sin(w), c2 = Math.cos(2 * w), s2w = Math.sin(2 * w); let h = 1;
      for (let j = 0; j < 5; j++) { const A = co[j * 3], B = co[j * 3 + 1], C = co[j * 3 + 2], re = 1 - B * c1 - C * c2, im = B * s1 + C * s2w; h *= A / Math.hypot(re, im); }
      if (nas) { h *= nA / Math.hypot(1 - nB * c1 - nC * c2, nB * s1 + nC * s2w); h *= Math.hypot(zA + zB * c1 + zC * c2, -(zB * s1 + zC * s2w)); }
      const e = 1 / (k * k); pin += e; pout += h * h * e;
    }
    const tgOut = Math.sqrt(pin / (pout + 1e-12)) * 0.8;
    if (!(this.fOut > 0)) this.fOut = tgOut; const out0 = this.fOut; this.fOut = tgOut;
    // breath: aspiration noise shaped by the tract, voiced part darker; at full it's a whisper
    const br = wt === 'breath' ? wa : 0, eK = 1 - Math.exp(-1 / (0.01 * ZSR)), tK = 1 - Math.exp(-TWO_PI * 2500 / ZSR);
    // creak: irregular pulses at about half the pitch (vocal fry, Danish stød)
    const ck = wt === 'creak' ? wa : 0, ckInc = Math.max(20, f0) * 0.5 / ZSR;
    let ckG = null;
    if (ck) { ckG = ZFilter.mul; for (let i = 0; i < n; i++) { this.ck += ckInc * this.ckJ; if (this.ck >= 1) { this.ck -= 1; this.ckJ = 0.75 + this.rnd() * 0.5; } ckG[i] = 1 - ck * 0.9 * (1 - Math.exp(-this.ck * 9)); } }
    for (let c = 0; c < 2; c++) {
      const X = c ? R : L, o = c * 16;
      for (let i = 0; i < n; i++) {
        let x = X[i];
        if (br) { const ax = Math.abs(x); s[o + 12] += (ax - s[o + 12]) * eK; s[o + 13] += (x - s[o + 13]) * tK; x = (x * (1 - 0.5 * br) + s[o + 13] * 0.5 * br) * (1 - 0.55 * br * br) + (this.rnd() * 2 - 1) * s[o + 12] * br * 2.4; }
        if (nas) {   // nasal zero then pole, before the oral formants
          const z1 = s2[o], z2 = s2[o + 1], yz = zA * x + zB * z1 + zC * z2; s2[o + 1] = z1; s2[o] = x;
          const p1 = s2[o + 2], p2 = s2[o + 3], yp = nA * yz + nB * p1 + nC * p2; s2[o + 3] = p1; s2[o + 2] = yp; x = yp;
        }
        let y = x;
        for (let j = 4; j >= 0; j--) {   // F5 → F1 (Klatt order)
          const q = o + j * 2, y1 = s[q], y2 = s[q + 1], yy = co[j * 3] * y + co[j * 3 + 1] * y1 + co[j * 3 + 2] * y2;
          s[q + 1] = y1; s[q] = Math.abs(yy) < 1e-20 ? 0 : yy; y = yy;
        }
        X[i] = y * (out0 + (tgOut - out0) * (i + 1) / n) * (ckG ? ckG[i] : 1);
      }
    }
  }
}
ZFilter.tL = new Float32Array(1024); ZFilter.tR = new Float32Array(1024); ZFilter.sL = new Float32Array(1024); ZFilter.sR = new Float32Array(1024); ZFilter.mul = new Float32Array(1024); ZFilter.ff = new Float64Array(6); ZFilter.co = new Float64Array(20);
var ZFKEYS = ['f1', 'f2', 'f3', 'f4', 'f5', 'f6'], ZROUTE = ['osc1', 'osc2', 'pure', 'sub', 'noise'];

/* ---------- FX: biquads ---------- */
// RBJ cookbook. type: lp hp bp peak ls hs. returns [b0,b1,b2,a1,a2]
function zBq(type, f, Q, db) {
  f = Math.min(0.45 * ZSR, Math.max(10, f)); const w = TWO_PI * f / ZSR, cs = Math.cos(w), sn = Math.sin(w), al = sn / (2 * Q), A = Math.pow(10, (db || 0) / 40);
  let b0, b1, b2, a0, a1, a2;
  switch (type) {
    case 'lp': b0 = (1 - cs) / 2; b1 = 1 - cs; b2 = b0; a0 = 1 + al; a1 = -2 * cs; a2 = 1 - al; break;
    case 'hp': b0 = (1 + cs) / 2; b1 = -(1 + cs); b2 = b0; a0 = 1 + al; a1 = -2 * cs; a2 = 1 - al; break;
    case 'peak': b0 = 1 + al * A; b1 = -2 * cs; b2 = 1 - al * A; a0 = 1 + al / A; a1 = -2 * cs; a2 = 1 - al / A; break;
    case 'ls': { const s = 2 * Math.sqrt(A) * al; b0 = A * ((A + 1) - (A - 1) * cs + s); b1 = 2 * A * ((A - 1) - (A + 1) * cs); b2 = A * ((A + 1) - (A - 1) * cs - s); a0 = (A + 1) + (A - 1) * cs + s; a1 = -2 * ((A - 1) + (A + 1) * cs); a2 = (A + 1) + (A - 1) * cs - s; break; }
    case 'hs': { const s = 2 * Math.sqrt(A) * al; b0 = A * ((A + 1) + (A - 1) * cs + s); b1 = -2 * A * ((A - 1) + (A + 1) * cs); b2 = A * ((A + 1) + (A - 1) * cs - s); a0 = (A + 1) - (A - 1) * cs + s; a1 = 2 * ((A - 1) - (A + 1) * cs); a2 = (A + 1) - (A - 1) * cs - s; break; }
    default: b0 = 1; b1 = b2 = a1 = a2 = 0; a0 = 1;
  }
  return [b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0];
}
function zBqMag(c, f) { const w = TWO_PI * f / ZSR, c1 = Math.cos(w), s1 = Math.sin(w), c2 = Math.cos(2 * w), s2 = Math.sin(2 * w); const nr = c[0] + c[1] * c1 + c[2] * c2, ni = -(c[1] * s1 + c[2] * s2), dr = 1 + c[3] * c1 + c[4] * c2, di = -(c[3] * s1 + c[4] * s2); return Math.sqrt((nr * nr + ni * ni) / (dr * dr + di * di)); }
// run a cascade of biquads in place on one channel; st holds 2 states per stage
function zBqRun(cs, st, o, X, n) {
  for (let s = 0; s < cs.length; s++) {
    const [b0, b1, b2, a1, a2] = cs[s], q = o + s * 2; let z1 = st[q], z2 = st[q + 1];
    for (let i = 0; i < n; i++) { const x = X[i], y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; X[i] = y; }
    st[q] = z1; st[q + 1] = z2;
  }
}
var ZCABS = {
  combo: m => [zBq('hp', 90, 0.7), zBq('peak', 1600, 1, 3), zBq('lp', 6000 * m, 0.7), zBq('lp', 6500 * m, 0.55)],
  '4x12': m => [zBq('hp', 75, 0.7), zBq('peak', 110, 1.2, 4), zBq('peak', 2400, 1.4, -3), zBq('lp', 4800 * m, 0.75), zBq('lp', 5300 * m, 0.6)],
  bright: m => [zBq('hp', 100, 0.7), zBq('peak', 3000, 0.9, 3), zBq('lp', 9500 * m, 0.7)],
  dark: m => [zBq('hp', 70, 0.7), zBq('peak', 400, 0.9, 2), zBq('lp', 2900 * m, 0.7), zBq('lp', 3400 * m, 0.6)]
};
function zFxCoefs(P, f0) { // per-block coefficient sets for the distortion chain
  const pre = P.xpre || {}, tone = P.xtone || {}, cab = P.xcab || {}, m = Math.pow(2, (cab.mic || 0) * 0.7);
  return {
    pre: [zBq('hp', Math.min(1500, Math.max(20, f0 * (0.5 + (pre.tight || 0) * 2.5))), 0.75), zBq('peak', pre.pushF || 900, 0.8, (pre.push || 0) * 12)],
    tone: [zBq('ls', 120, 0.7, tone.bass || 0), zBq('peak', tone.midF || 800, 0.9, tone.mid || 0), zBq('hs', 3200, 0.7, tone.treble || 0)],
    cab: (ZCABS[cab.type] || ZCABS['4x12'])(m)
  };
}
/* ---------- Cycle: real-time wavecycle processes, locked to the voice pitch ---------- */
var ZCYC = ['multiply', 'divide', 'harmonic', 'telescope', 'repeat', 'omit', 'shuffle', 'fractal'];
class ZCycle {
  constructor() { const RN = 8192; this.ring = new Float32Array(RN * 2); this.w = 0; this.tab = new Float32Array(2 * 8 * 256); this.nt = 0; this.ph = 0; this.k = 0; this.hold = 0; this.rev = false; this.sh = 0; this.yl = 0; this.yr = 0; this.since = 999; this.ri = 1e-6; this.ro = 1e-6; this.T = 100; this.fac = 1; this.rnd = new ZRand(77); this.prevX = 0; }
  capture(T) {
    const RN = 8192, slot = this.nt % 8;
    for (let c = 0; c < 2; c++) { const o = (c * 8 + slot) * 256; for (let j = 0; j < 256; j++) { let p = this.w - T + j * T / 256; p = ((p % RN) + RN) % RN; const i = Math.floor(p), t = p - i, a = this.ring[c * RN + i], b = this.ring[c * RN + ((i + 1) & (RN - 1))]; this.tab[o + j] = a + (b - a) * t; } }
    this.nt++;
  }
  rd(c, back, ph) { const slot = (((this.nt - 1 - back) % 8) + 8) % 8, o = (c * 8 + slot) * 256, f = (ph - Math.floor(ph)) * 256, i = f | 0, t = f - i; return this.tab[o + (i & 255)] + (this.tab[o + ((i + 1) & 255)] - this.tab[o + (i & 255)]) * t; }
  process(C, L, R, n, f0) {
    const RN = 8192, proc = C.proc || 'repeat', N = Math.max(2, Math.round(C.n || 2)), chaos = C.chaos || 0, mix = C.mix ?? 1;
    const inc = Math.max(20, f0) / ZSR, ks = 1 - Math.exp(-1 / (0.15 * ZSR));
    let rin = 0, rout = 0;
    for (let i = 0; i < n; i++) {
      const xl = L[i], xr = R[i];
      this.ring[this.w] = xl; this.ring[RN + this.w] = xr; this.w = (this.w + 1) & (RN - 1);
      this.T += 1;
      // cycle boundary: exact pitch period, or (with chaos) CDP-style rising zero crossings with jitter
      this.ph += inc * this.fac; let boundary = false;
      if (this.ph >= 1) { this.ph -= 1; boundary = true; }
      if (chaos > 0.05 && this.prevX <= 0 && xl > 0 && this.ph > 0.5 * (1 - chaos) && this.rnd.next() < chaos) { this.ph = 0; boundary = true; }
      this.prevX = xl;
      if (boundary) {
        const T = Math.min(RN - 4, Math.max(8, chaos > 0.05 ? this.T : 1 / inc)); this.capture(T); this.T = 0; this.k++; this.since = 0;
        this.fac = 1 + chaos * (this.rnd.next() - 0.5) * 0.8;
        if (proc === 'repeat' || proc === 'divide') { if (this.k % N === 0) this.hold = this.nt - 1; }
        if (proc === 'shuffle') { this.sh = Math.floor(this.rnd.next() * Math.min(6, this.nt)); this.rev = this.rnd.next() < 0.35; }
      }
      if (this.nt < 2) { L[i] = xl; R[i] = xr; continue; }
      const ph = this.ph; let yl, yr;
      const back = (idx) => Math.max(0, this.nt - 1 - idx);
      switch (proc) {
        case 'multiply': yl = this.rd(0, 0, ph * N); yr = this.rd(1, 0, ph * N); break;
        case 'divide': { const b = back(this.hold), p = ((this.k % N) + ph) / N; yl = this.rd(0, b, p); yr = this.rd(1, b, p); break; }
        case 'harmonic': { yl = 0; yr = 0; let ws = 0; for (let h = 1; h <= N + 1; h++) { const w = 1 / h; yl += this.rd(0, 0, ph * h) * w; yr += this.rd(1, 0, ph * h) * w; ws += w; } yl /= ws * 0.6; yr /= ws * 0.6; break; }
        case 'telescope': { yl = 0; yr = 0; const m = Math.min(N, this.nt, 8); for (let b = 0; b < m; b++) { yl += this.rd(0, b, ph); yr += this.rd(1, b, ph); } yl /= m; yr /= m; break; }
        case 'repeat': { const b = back(this.hold); yl = this.rd(0, b, ph); yr = this.rd(1, b, ph); break; }
        case 'omit': { const g = (this.k % N === N - 1) ? 0 : 1; yl = xl * g; yr = xr * g; break; }
        case 'shuffle': { const p = this.rev ? 1 - ph : ph; yl = this.rd(0, this.sh, p); yr = this.rd(1, this.sh, p); break; }
        default: { yl = 0; yr = 0; let a = 1, ws = 0; for (let d = 0; d < Math.min(4, N); d++) { const s = Math.pow(3, d); yl += this.rd(0, 0, ph * s) * a; yr += this.rd(1, 0, ph * s) * a; ws += a; a *= 0.55; } yl /= ws * 0.7; yr /= ws * 0.7; }
      }
      // guardrail: declick the first samples of each new cycle unless chaos is up
      if (chaos < 0.5 && this.since < 24) { const kk = 0.15 + this.since / 30; yl = this.yl + (yl - this.yl) * kk; yr = this.yr + (yr - this.yr) * kk; }
      this.since++; this.yl = yl; this.yr = yr;
      rin += xl * xl + xr * xr; rout += yl * yl + yr * yr;
      L[i] = xl + (yl - xl) * mix; R[i] = xr + (yr - xr) * mix;
    }
    // guardrail: level-match (Omit / Repeat change loudness a lot)
    this.ri += (rin / n - this.ri) * (1 - Math.exp(-n / (0.2 * ZSR))); this.ro += (rout / n - this.ro) * (1 - Math.exp(-n / (0.2 * ZSR)));
    const g = Math.min(2.5, Math.max(0.4, Math.sqrt(this.ri / (this.ro + 1e-12))));
    const gm = 1 + (g - 1) * mix; for (let i = 0; i < n; i++) { L[i] *= gm; R[i] *= gm; }
  }
}
/* ---------- the per-voice distortion chain ---------- */
// fast tanh (rational approx, exact enough for saturation, ~4x cheaper)
function zTanh(x) { if (x > 3) return 1; if (x < -3) return -1; const x2 = x * x; return x * (27 + x2) / (27 + 9 * x2); }
var ZCHARS = ['metal', 'overdrive', 'fuzz', 'bass', 'tape', 'destroy'];
class ZDist {
  constructor() { this.st = new Float32Array(64); this.cyc = new ZCycle(); this.dryL = new Float32Array(128); this.dryR = new Float32Array(128); this.prev = new Float32Array(6); this.lp = new Float32Array(8); this.env = 0; this.ri = 1e-6; this.ro = 1e-6; this.hold = [0, 0]; this.hc = 0; this.bl = new Float32Array(4); this.bsp = new Float32Array(4); this.loL = new Float32Array(128); this.loR = new Float32Array(128); }
  active(P) { return ['xpre', 'xcyc', 'xdrv', 'xtone', 'xcab', 'xblend'].some(k => P[k] && P[k].on); }
  process(P, co, L, R, n, f0, vel) {
    if (this.dryL.length < n) { this.dryL = new Float32Array(n); this.dryR = new Float32Array(n); }
    this.dryL.set(L.subarray(0, n)); this.dryR.set(R.subarray(0, n));
    const st = this.st;
    if (P.xpre && P.xpre.on) { zBqRun(co.pre, st, 0, L, n); zBqRun(co.pre, st, 4, R, n); }
    // bass lock: the lows (<150 Hz) skip cycle / drive / tone / cab and rejoin clean, so heavy drive can't smear the pitch
    const split = P.guard && P.guard.basslock && ((P.xdrv && P.xdrv.on) || (P.xcyc && P.xcyc.on));
    if (split) {
      if (this.loL.length < n) { this.loL = new Float32Array(n); this.loR = new Float32Array(n); }
      const k = 1 - Math.exp(-TWO_PI * 150 / ZSR), b = this.bsp;
      for (let i = 0; i < n; i++) { b[0] += (L[i] - b[0]) * k; b[1] += (b[0] - b[1]) * k; this.loL[i] = b[1]; L[i] -= b[1]; b[2] += (R[i] - b[2]) * k; b[3] += (b[2] - b[3]) * k; this.loR[i] = b[3]; R[i] -= b[3]; }
    }
    if (P.xcyc && P.xcyc.on) this.cyc.process(P.xcyc, L, R, n, f0);
    if (P.xdrv && P.xdrv.on) this.drive(P.xdrv, L, R, n, vel);
    if (P.xtone && P.xtone.on) { zBqRun(co.tone, st, 8, L, n); zBqRun(co.tone, st, 14, R, n); }
    if (P.xcab && P.xcab.on) { zBqRun(co.cab, st, 20, L, n); zBqRun(co.cab, st, 32, R, n); }
    if (split) for (let i = 0; i < n; i++) { L[i] += this.loL[i]; R[i] += this.loR[i]; }
    if (P.xblend && P.xblend.on) { const B = P.xblend, bl = B.blend || 0, out = Math.pow(10, (B.out || 0) / 20); for (let i = 0; i < n; i++) { L[i] = (L[i] + this.dryL[i] * bl) * out; R[i] = (R[i] + this.dryR[i] * bl) * out; } }
  }
  drive(D, L, R, n, vel) {
    const ch = D.char || 'overdrive', dr = Math.min(1, Math.max(0, (D.drive ?? 0.5) * (1 - (D.vel || 0) + (D.vel || 0) * vel)));
    const stages = Math.max(1, Math.min(3, Math.round(D.stages || 1))), gT = 1 + dr * dr * (ch === 'tape' ? 8 : ch === 'metal' ? 120 : 60), g = Math.pow(gT, 1 / stages);
    const gateDb = D.gate ?? -90, gateOn = gateDb > -88, ka = 1 - Math.exp(-1 / (0.002 * ZSR)), kr = 1 - Math.exp(-1 / (0.06 * ZSR));
    const kInter = 1 - Math.exp(-TWO_PI * 7000 / ZSR), kBass = 1 - Math.exp(-TWO_PI * 150 / ZSR);
    const bits = Math.pow(2, 14 - dr * 11), hold = Math.max(1, Math.round(1 + dr * 14));
    const sh = (x) => {
      switch (ch) {
        case 'metal': return zTanh(x * g);
        case 'overdrive': return zTanh(x * g + 0.25) - 0.2449;
        case 'fuzz': { const y = x * g * 1.5 + fb; return (y > 1 ? 1 : y < -1 ? -1 : y) - fbc; }
        case 'tape': { const y = x * g; return y / (1 + Math.abs(y)); }
        case 'destroy': return Math.sin(x * g * 1.2);
        default: return zTanh(x * g);
      }
    };
    let rin = 0, rout = 0, fb = 0, fbc = 0;
    for (let c = 0; c < 2; c++) {
      const X = c ? R : L;
      for (let i = 0; i < n; i++) {
        let x = X[i]; rin += x * x;
        if (c === 0) { const a = Math.max(Math.abs(L[i]), Math.abs(R[i])); this.env += (a - this.env) * (a > this.env ? ka : kr); }
        if (ch === 'fuzz') { fb = 0.3 * (1 - Math.min(1, this.env * 4)); fbc = fb > 1 ? 1 : fb; }
        let low = 0;
        if (ch === 'bass') { this.bl[c] += (x - this.bl[c]) * kBass; low = this.bl[c]; x -= low; }
        for (let s = 0; s < stages; s++) {
          // 2x oversampled shaper: shape the in-between point too, then average
          const pi = c * 3 + s, mid = 0.5 * (this.prev[pi] + x); this.prev[pi] = x;
          x = 0.5 * (sh(mid) + sh(x));
          if (stages > 1) { const q = c * 4 + s; this.lp[q] += (x - this.lp[q]) * kInter; x = this.lp[q]; }
        }
        if (ch === 'destroy') { if (c === 0) { if (++this.hc >= hold) this.hc = 0; } if (this.hc === 0) this.hold[c] = Math.round(x * bits) / bits; x = this.hold[c]; }
        if (ch === 'bass') x = low * 1.2 + x * 0.8;
        if (gateOn) { const edb = 20 * Math.log10(this.env + 1e-9); if (edb < gateDb) x *= Math.max(0, 1 - (gateDb - edb) / 12); }
        X[i] = x; rout += x * x;
      }
    }
    // guardrail: automatic level matching (more drive ≠ louder), then the level trim
    const k = 1 - Math.exp(-n / (0.25 * ZSR)); this.ri += (rin / n - this.ri) * k; this.ro += (rout / n - this.ro) * k;
    const gm = Math.min(4, Math.max(0.1, Math.sqrt(this.ri / (this.ro + 1e-12)))) * Math.pow(10, (D.level || 0) / 20);
    for (let i = 0; i < n; i++) { L[i] *= gm; R[i] *= gm; }
  }
}
/* ---------- space FX on the mix ---------- */
class ZDelay {
  constructor() { this.N = 1 << 18; this.L = new Float32Array(this.N); this.R = new Float32Array(this.N); this.w = 0; this.lpL = 0; this.lpR = 0; this.t = 0.3 * ZSR; }
  process(D, L, R, n, bpm) {
    const want = D.sync ? (60 / bpm) * (ZSYNC[D.div] || 1) * (D.dotted ? 1.5 : 1) : (D.time || 0.3);
    const tgt = Math.min(this.N - 4, Math.max(8, want * ZSR)), fb = Math.min(0.95, Math.max(0, D.fb ?? 0.4)), mix = D.mix ?? 0.3, ping = !!D.ping;
    const kl = 1 - Math.exp(-TWO_PI * (D.tone || 6000) / ZSR), N = this.N;
    for (let i = 0; i < n; i++) {
      this.t += (tgt - this.t) * 0.0005;   // glide delay-time changes (tape-style, no clicks)
      let p = this.w - this.t; if (p < 0) p += N; const j = Math.floor(p), f = p - j, j1 = (j + 1) & (N - 1);
      const dl = this.L[j] + (this.L[j1] - this.L[j]) * f, dr = this.R[j] + (this.R[j1] - this.R[j]) * f;
      this.lpL += (dl - this.lpL) * kl; this.lpR += (dr - this.lpR) * kl;
      const xl = L[i], xr = R[i];
      const inL = ping ? 0.5 * (xl + xr) : xl, inR = ping ? 0 : xr;
      this.L[this.w] = Math.tanh(inL + (ping ? this.lpR : this.lpL) * fb); this.R[this.w] = Math.tanh(inR + (ping ? this.lpL : this.lpR) * fb);
      L[i] = xl + this.lpL * mix; R[i] = xr + this.lpR * mix;
      this.w = (this.w + 1) & (N - 1);
    }
  }
}
class ZReverb {
  constructor() {
    const sc = ZSR / 44100, cl = [1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617], al = [556, 441, 341, 225];
    this.c = [0, 1].map(ch => cl.map(l => ({ b: new Float32Array(Math.ceil((l + ch * 23) * sc * 1.6) + 8), i: 0, f: 0, len: Math.round((l + ch * 23) * sc) })));
    this.a = [0, 1].map(ch => al.map(l => ({ b: new Float32Array(Math.round((l + ch * 23) * sc) + 2), i: 0 })));
    this.pd = new Float32Array(Math.round(0.25 * ZSR) * 2); this.pw = 0;
    this.ch = new Float32Array(1 << 13); this.cw = 0; this.cph = 0;
  }
  process(V, L, R, n) {
    const mix = V.mix ?? 0.25;
    if (V.mode === 'chorus') {
      const N = this.ch.length / 2, rate = V.rate ?? 0.6, depth = (V.depth ?? 0.5) * 0.006 * ZSR, base = 0.012 * ZSR, width = V.width ?? 1;
      for (let i = 0; i < n; i++) {
        const xl = L[i], xr = R[i]; this.ch[this.cw] = xl; this.ch[N + this.cw] = xr;
        this.cph += rate / ZSR; if (this.cph > 1) this.cph -= 1;
        let yl = 0, yr = 0;
        for (let v = 0; v < 3; v++) {
          const ph = TWO_PI * (this.cph + v / 3), dl = base + depth * (1 + Math.sin(ph)) * 0.5, dr = base + depth * (1 + Math.sin(ph + Math.PI / 2 * width)) * 0.5;
          const rd = (o, d) => { let p = this.cw - d; if (p < 0) p += N; const j = Math.floor(p), f = p - j; return this.ch[o + j] + (this.ch[o + ((j + 1) % N)] - this.ch[o + j]) * f; };
          yl += rd(0, dl); yr += rd(N, dr);
        }
        L[i] = xl + (yl / 3 - xl) * mix * 0.9; R[i] = xr + (yr / 3 - xr) * mix * 0.9;
        this.cw = (this.cw + 1) % N;
      }
      return;
    }
    const size = 0.4 + (V.size ?? 0.6) * 0.6, fbk = 0.7 + Math.min(0.28, (V.decay ?? 0.6) * 0.28), damp = (V.damp ?? 0.4) * 0.85, width = V.width ?? 1;
    const pdN = this.pd.length / 2, pre = Math.min(pdN - 1, Math.round((V.pre || 0) * ZSR));
    for (let i = 0; i < n; i++) {
      const xl = L[i], xr = R[i];
      this.pd[this.pw] = xl; this.pd[pdN + this.pw] = xr;
      let rp = this.pw - pre; if (rp < 0) rp += pdN; this.pw = (this.pw + 1) % pdN;
      const inp = (this.pd[rp] + this.pd[pdN + rp]) * 0.015;
      const out = [0, 0];
      for (let c = 0; c < 2; c++) {
        let s = 0;
        for (const cb of this.c[c]) { const len = Math.max(8, Math.round(cb.len * size)); const y = cb.b[cb.i]; cb.f = y * (1 - damp) + cb.f * damp; cb.b[cb.i] = inp + cb.f * fbk; cb.i = (cb.i + 1) % len; s += y; }
        for (const ap of this.a[c]) { const y = ap.b[ap.i]; ap.b[ap.i] = s + y * 0.5; s = y - s * 0.5 * 1; ap.i = (ap.i + 1) % ap.b.length; }
        out[c] = s;
      }
      const wl = out[0] * (0.5 + width / 2) + out[1] * (0.5 - width / 2), wr = out[1] * (0.5 + width / 2) + out[0] * (0.5 - width / 2);
      L[i] = xl * (1 - mix * 0.5) + wl * mix; R[i] = xr * (1 - mix * 0.5) + wr * mix;
    }
  }
}
class ZFlange {
  constructor() { this.N = 2048; this.b = new Float32Array(this.N * 2); this.w = 0; this.ph = 0; this.ap = new Float32Array(48); this.fbv = [0, 0]; }
  process(F, L, R, n) {
    const mix = F.mix ?? 0.5, rate = F.rate ?? 0.3, depth = F.depth ?? 0.6, fb = Math.max(-0.92, Math.min(0.92, ((F.fb ?? 0.5) - 0.5) * 2 * 0.92));
    if (F.mode === 'phaser') {
      const stages = Math.max(2, Math.min(12, Math.round(F.stages || 6))), center = F.center || 800;
      for (let i = 0; i < n; i++) {
        this.ph += rate / ZSR; if (this.ph > 1) this.ph -= 1;
        for (let c = 0; c < 2; c++) {
          const X = c ? R : L, x = X[i], m = Math.sin(TWO_PI * (this.ph + c * 0.25)), fc = Math.min(0.4 * ZSR, center * Math.pow(2, m * depth * 2.5));
          const t = Math.tan(Math.PI * fc / ZSR), a = (t - 1) / (t + 1);
          let y = x + this.fbv[c] * fb;
          for (let s = 0; s < stages; s++) { const q = c * 12 + s, z = this.ap[q], o = a * y + z; this.ap[q] = y - a * o; y = o; }
          this.fbv[c] = Math.tanh(y); X[i] = x + (y - x) * mix * 0.5 + (mix > 0 ? 0 : 0);
          X[i] = x * (1 - mix * 0.5) + y * mix * 0.5;
        }
      }
      return;
    }
    const N = this.N, base = (F.delay ?? 0.3) * 0.008 * ZSR + 8, dep = depth * 0.004 * ZSR;
    for (let i = 0; i < n; i++) {
      this.ph += rate / ZSR; if (this.ph > 1) this.ph -= 1;
      for (let c = 0; c < 2; c++) {
        const X = c ? R : L, x = X[i], d = base + dep * (1 + Math.sin(TWO_PI * (this.ph + c * 0.25))) * 0.5;
        let p = this.w - d; if (p < 0) p += N; const j = Math.floor(p), f = p - j, y = this.b[c * N + j] + (this.b[c * N + ((j + 1) % N)] - this.b[c * N + j]) * f;
        this.b[c * N + this.w] = Math.tanh(x + y * fb);
        X[i] = x * (1 - mix * 0.5) + y * mix * 0.7;
      }
      this.w = (this.w + 1) % N;
    }
  }
}

/* ---------- 3-band compressor (downward above the top bar, upward below the bottom bar) ---------- */
class ZComp {
  constructor() { this.s = new Float32Array(8); this.env = new Float32Array(3); this.gd = new Float32Array(3); this.gl = new Float32Array(3).fill(1); this.dbv = new Float32Array(3).fill(-90); this.mIn = new Float32Array(3).fill(-90); this.mOut = new Float32Array(3).fill(-90); this.mGr = new Float32Array(3); this.pk = new Float32Array(3); }
  process(L, R, n, C) {
    if (!C || !C.on) { for (let b = 0; b < 3; b++) { this.mIn[b] = -90; this.mOut[b] = -90; this.mGr[b] = 0; } return; }
    const co = f => { const g = Math.tan(Math.PI * f / ZSR), k = Math.SQRT2, a1 = 1 / (1 + g * (g + k)); return [a1, g * a1, g * g * a1]; };
    const c1 = co(C.x1 || 200), c2 = co(C.x2 || 3000), s = this.s;
    const at = Math.exp(-1 / (Math.max(0.0005, C.att) * ZSR)), rl = Math.exp(-1 / (Math.max(0.005, C.rel) * ZSR)), mix = C.mix ?? 1;
    const T = [], G = [], fa = Math.exp(-1 / (0.0003 * ZSR));
    for (let b = 0; b < 3; b++) { const k = b + 1; T.push([C['th' + k] ?? -12, 1 - 1 / (1 / (1 - 0.95 * (C['rh' + k] ?? 0.5))), C['tl' + k] ?? -40, 1 - 1 / (1 / (1 - 0.95 * (C['rl' + k] ?? 0.3)))]); G.push(C['g' + k] ?? 1); }
    const lp = (x, c, o) => { const v3 = x - s[o + 1], v1 = c[0] * s[o] + c[1] * v3, v2 = s[o + 1] + c[1] * s[o] + c[2] * v3; s[o] = 2 * v1 - s[o]; s[o + 1] = 2 * v2 - s[o + 1]; return v2; };
    const pin = [-90, -90, -90], pout = [-90, -90, -90], pgr = [0, 0, 0];
    for (let i = 0; i < n; i++) {
      const xl = L[i], xr = R[i];
      const ll = lp(xl, c1, 0), lr = lp(xr, c1, 2), rlx = xl - ll, rrx = xr - lr, ml = lp(rlx, c2, 4), mr = lp(rrx, c2, 6);
      const bl = [ll, ml, rlx - ml], br = [lr, mr, rrx - mr];
      let ol = 0, or = 0;
      for (let b = 0; b < 3; b++) {
        const lvl = Math.max(Math.abs(bl[b]), Math.abs(br[b])), e = this.env[b];
        this.env[b] = lvl > e ? at * e + (1 - at) * lvl : rl * e + (1 - rl) * lvl;
        const pe = this.pk[b]; this.pk[b] = lvl > pe ? fa * pe + (1 - fa) * lvl : rl * pe + (1 - rl) * lvl;
        if ((i & 3) === 0) {   // gain computer every 4 samples (envelope still per sample)
          const db = 20 * Math.log10(this.env[b] + 1e-9), dbf = 20 * Math.log10(this.pk[b] + 1e-9), [th, sh, tl, sl] = T[b];
          let gdb = 0;
          if (db > th) gdb -= (db - th) * sh;                                                        // clamp loud parts down
          else if (dbf < tl && dbf > -72) gdb += Math.min(18, (tl - dbf) * sl) * Math.min(1, (dbf + 72) / 12);  // lift uses a fast peak detector: a new attack drops the lift at once // lift quiet parts (never the noise floor)
          this.gd[b] = gdb; this.gl[b] = Math.pow(10, gdb / 20) * G[b]; this.dbv[b] = db;
        }
        const g = this.gl[b], gdb = this.gd[b], db = this.dbv[b];
        ol += bl[b] * g; or += br[b] * g;
        if (db > pin[b]) pin[b] = db; const od = db + gdb + 20 * Math.log10(G[b] + 1e-9); if (od > pout[b]) pout[b] = od; if (Math.abs(gdb) > Math.abs(pgr[b])) pgr[b] = gdb;
      }
      L[i] = xl + (ol - xl) * mix; R[i] = xr + (or - xr) * mix;
    }
    for (let b = 0; b < 3; b++) { this.mIn[b] = Math.max(pin[b], this.mIn[b] - 1.2); this.mOut[b] = Math.max(pout[b], this.mOut[b] - 1.2); this.mGr[b] = pgr[b]; }
  }
}

/* ---------- envelopes & voices ---------- */
// guardrail floors: a 2.5 ms attack / 8 ms release never clicks, even on a sub-bass sine
var ZENV_MIN_A = 0.0025, ZENV_MIN_R = 0.008;
class ZEnv {
  constructor() { this.st = 0; this.v = 0; this.t = 0; this.tt = 0; this.rv = 0; this.v0 = 0; this.hr = false; this.kv = 0; }
  on(hr) { this.st = 1; this.t = 0; this.tt = 0; this.hr = !!hr; this.v0 = this.v; }
  off() { if (this.st && this.st < 6) { this.st = 6; this.t = 0; this.rv = this.v; } }
  kill() { if (this.st !== 7 && this.st !== 0) { this.st = 7; this.t = 0; this.kv = this.v; } else if (this.st === 0) this.v = 0; }   // guardrail: 8 ms raised-cosine fade, no corner at the end
  // stages: 1 delay, 2 attack, 3 hold, 4 decay, 5 sustain, 6 release, 7 fast kill. H&R envelopes skip decay/sustain.
  run(buf, n, E) {
    const dt = 1 / ZSR, dl = E.dl || 0, a = Math.max(ZENV_MIN_A, E.a), h = E.h || 0, d = Math.max(0.005, E.d), s = E.s, r = Math.max(ZENV_MIN_R, E.r);
    const ca = E.ac || 0, cd = E.dc || 0, cr = E.rc || 0, kT = 0.008;
    let st = this.st, v = this.v, t = this.t;
    for (let i = 0; i < n; i++) {
      switch (st) {
        case 1: if (t >= dl) { st = 2; t = 0; } break;
        case 2: v = this.v0 + (1 - this.v0) * zCurve(Math.min(1, t / a), ca); if (t >= a) { v = 1; st = 3; t = 0; } break;
        case 3: v = 1; if (t >= h) { t = 0; if (this.hr) { st = 6; this.rv = 1; } else st = 4; } break;
        case 4: v = 1 - (1 - s) * zCurve(Math.min(1, t / d), cd); if (t >= d) { v = s; st = 5; } break;
        case 5: v = s; break;
        case 6: v = this.rv * (1 - zCurve(Math.min(1, t / r), cr)); if (t >= r) { v = 0; st = 0; } break;
        case 7: { const x = t / kT; if (x >= 1) { v = 0; st = 0; } else v = this.kv * (0.5 + 0.5 * Math.cos(Math.PI * x)); break; }
      }
      t += dt; this.tt += dt; buf[i] = v;
    }
    this.st = st; this.v = v; this.t = t;
  }
  // x position (seconds) for the live monitor
  monX(E) { const ads = (E.dl || 0) + E.a + (E.h || 0) + E.d; return this.st === 6 ? ads + this.t : this.st === 5 ? ads : Math.min(this.tt, ads); }
}

/* ---------- waveshaper: level-independent, 2x oversampled, auto-gain, DC-blocked ---------- */
var ZSHAPERS = { drive: 1, fold: 1, asym: 1, rect: 1, crush: 1 };
var ZPHASEW = { bend: 1, sync: 1, squeeze: 1, mirror: 1 };
class ZShape {
  constructor() { this.ri = 1e-6; this.ro = 1e-6; this.prev = 0; this.dx = 0; this.dy = 0; }
  run(buf, n, type, amt) {
    if (!ZSHAPERS[type] || !(amt > 0.001)) return;
    const k = 1 - Math.exp(-1 / (0.05 * ZSR)), wet = Math.min(1, amt * 4);
    const kd = 1 + amt * 14, kf = (1 + amt * 6) * Math.PI * 0.5, ab = amt * 0.8, ak = 1 + amt * 6, ta = Math.tanh(ab), q = Math.pow(2, 8 - amt * 7);
    const sh = (x) => {
      switch (type) {
        case 'drive': return Math.tanh(kd * x);
        case 'fold': return Math.sin(x * kf);
        case 'asym': return Math.tanh(ak * x + ab) - ta;
        case 'rect': return (1 - amt) * x + amt * Math.abs(x);
        default: return Math.round(x * q) / q;
      }
    };
    for (let i = 0; i < n; i++) {
      const x = buf[i];
      this.ri += (x * x - this.ri) * k;
      const norm = 1 / (Math.sqrt(this.ri) * 2.5 + 1e-5);
      let y = 0.5 * (sh(0.5 * (this.prev + x) * norm) + sh(x * norm)); this.prev = x;
      const yy = y - this.dx + 0.995 * this.dy; this.dx = y; this.dy = yy;
      this.ro += (yy * yy - this.ro) * k;
      const g = Math.min(8, Math.sqrt(this.ri / (this.ro + 1e-12)));
      buf[i] = x + (yy * g - x) * wet;
    }
  }
}
var ZSRC = ['osc1', 'osc2', 'pure'];
var ZLA = 64;   // limiter look-ahead (~1.5 ms)
var ZLHOLD = 2000;   // guardrail: hold gain reduction ~45 ms — longer than any bass cycle, so the limiter never wobbles inside a wave (that reads as clipping on bass)
function zKnee(x) { const a = Math.abs(x); return a <= 0.9 ? x : Math.sign(x) * (0.9 + 0.1 * Math.tanh((a - 0.9) * 10)); }
class ZVoice {
  constructor(i) {
    this.id = i; this.env = new ZEnv(); this.hr = new ZEnv(); this.hrStarted = false;
    this.osc1 = new ZTable(i * 2 + 1); this.osc2 = new ZTable(i * 2 + 2); this.shp = { osc1: new ZShape(), osc2: new ZShape() }; this.shp2 = { osc1: new ZShape(), osc2: new ZShape() }; this.glide = new ZGlide(i * 7 + 3); this.raw = new ZRaw();
    this.uni = { osc1: [], osc2: [] }; this.uidx = i; this.ugp = { osc1: new Float64Array(8).fill(-1), osc2: new Float64Array(8).fill(-1) };
    this.shpR = { osc1: new ZShape(), osc2: new ZShape() }; this.shp2R = { osc1: new ZShape(), osc2: new ZShape() };
    this.xprev = { osc1: new Float32Array(1024), osc2: new Float32Array(1024), pure: new Float32Array(1024), sub: new Float32Array(1024), noise: new Float32Array(1024) }; this.nz = new ZNoise(); this.nz2 = new ZNoise(); this.nzSeed = 0; this.nzT = 0; this.sndU = []; this.subHz = 55; this.pxs = {}; this.pzl = 0; this.pzz = 0; this.VPprev = null; this.stepPrev = {}; this.stepSeen = {}; this.tailT = 0; this.xs = {}; this.pPos = 0;
    this.ph = { osc1: zPhState(), osc2: zPhState(), pure: zPhState() };
    this.menv2 = new ZEnv(); this.menv3 = new ZEnv(); this.menvL = [null, new ZEnv(), new ZEnv(), new ZEnv()]; this.lfoE = { env2: zPhState(), env3: zPhState() }; this.lfo = [null, zPhState(), zPhState(), zPhState()]; this.lv = {}; this.vals = {}; this.fs = ZFKEYS.map(() => new ZFilter()); this.dist = new ZDist();
    this.active = false; this.note = 60; this.vel = 1; this.released = false; this.age = 0; this.subPh = 0; this.pureOn = false; this.pureGain = 0; this.pureKill = false; this.dying = false; this.pitch = 60; this.target = 60; this.gFrom = 60; this.gT = 0; this.gDur = 0;
  }
  start(note, vel, age, from, gdur) { this.tailT = 0;
    this.note = note; this.target = note; this.pitch = from ?? note; this.gFrom = this.pitch; this.gT = 0; this.gDur = (from != null && gdur > 0) ? gdur : 0;
    this.vel = vel; this.age = age; this.active = true; this.released = false; this.hrStarted = false;
    this.env.v = 0; this.env.on(false); this.hr.st = 0; this.hr.v = 0; this.shp.osc1 = new ZShape(); this.shp.osc2 = new ZShape(); this.shp2.osc1 = new ZShape(); this.shp2.osc2 = new ZShape();
    this.shpR.osc1 = new ZShape(); this.shpR.osc2 = new ZShape(); this.shp2R.osc1 = new ZShape(); this.shp2R.osc2 = new ZShape();
    this.xs = {}; for (const k in this.xprev) this.xprev[k].fill(0);
    for (const k of ['osc1', 'osc2']) { this.ugp[k].fill(-1); this.uni[k].forEach((t, u) => { t.reset(); t.phase = zHash(age * 13.7 + u * 7.3 + this.uidx); }); }
    for (const k of ZSRC) this.ph[k] = zPhState();
    this.menv2.v = 0; this.menv2.on(false); this.menv3.v = 0; this.menv3.on(false); for (let i = 1; i <= 3; i++) { this.menvL[i].v = 0; this.menvL[i].on(false); } this.lfoE = { env2: zPhState(), env3: zPhState() }; this.lfo = [null, zPhState(), zPhState(), zPhState()]; this.lv = {};
    this.osc1.reset(); this.osc2.reset(); this.glide.reset(); for (const f of this.fs) f.reset(); this.dist = new ZDist(); this.raw.reset(); this.subPh = 0; this.pureKill = false; this.pureGain = 0;
  }
  // mono/legato retrigger without a new voice: oscillators keep their phase, envelopes restart from where they are (no click)
  retrig(note, vel, age, gdur) {
    this.glideTo(note, gdur); this.vel = vel; this.age = age; this.released = false; this.hrStarted = false; this.dying = false;
    this.env.on(false); this.hr.kill(); this.menv2.on(false); this.menv3.on(false); for (let i = 1; i <= 3; i++) this.menvL[i].on(false); this.lfoE = { env2: zPhState(), env3: zPhState() }; this.lfo = [null, zPhState(), zPhState(), zPhState()];
    for (const k of ZSRC) this.ph[k] = zPhState();
    for (const f of this.fs) f.age = 0;   // filter ping warps strike again on a mono retrigger
  }
  uniTab(src, u) { const a = this.uni[src]; while (a.length < u) a.push(new ZTable(this.uidx * 64 + (src === 'osc1' ? 0 : 32) + a.length + 3)); return a[u - 1]; }
  glideTo(note, dur) { this.gFrom = this.pitch; this.target = note; this.note = note; this.gT = 0; this.gDur = dur > 0 ? dur : 0; if (!this.gDur) this.pitch = note; }
  release() { if (!this.released) { this.released = true; this.env.off(); this.menv2.off(); this.menv3.off(); this.menvL[1].off(); this.menvL[2].off(); this.menvL[3].off(); this.hr.v = 0; this.hr.on(true); this.hrStarted = true; } }
}

/* ---------- the processor ---------- */
var ZBase = (typeof AudioWorkletProcessor !== 'undefined') ? AudioWorkletProcessor : class { constructor() { this.port = { postMessage() { }, onmessage: null }; } };
class ZorpProcessor extends ZBase {
  constructor() {
    super();
    this.samples = {}; this.params = null; this.fft = new ZFFT(Z.N); this.win = zHann(Z.N);
    this.tre = new Float32Array(Z.TBL); this.tim = new Float32Array(Z.TBL); this.nre = new Float32Array(Z.N); this.nim = new Float32Array(Z.N);
    this.cr = new Float32Array(600); this.ci = new Float32Array(600); this.bandMag = new Float32Array(Z.NB);
    this.voices = []; for (let i = 0; i < 12; i++) this.voices.push(new ZVoice(i));
    this.age = 0; this.g = { osc1: zPhState(), osc2: zPhState(), pure: zPhState() };
    this.gGlide = new ZGlide(999); this.gRaw = new ZRaw(); this.gGate = 0; this.glfo = [null, zPhState(), zPhState(), zPhState()]; this.gfs = ZFKEYS.map(() => new ZFilter()); this.lastF0 = 261.6; this.lastNote = 60; this.mw = 0; this.mwS = 0; this.pb = 0; this.pbS = 0; this.stack = []; this.lastPitch = null; this.comp = new ZComp(); this.gdist = new ZDist(); this.dly = new ZDelay(); this.rev = new ZReverb(); this.flg = new ZFlange(); this.modGroups = []; this.scratch = new Float32Array(128); this.gvals = {};
    this.bufN = 128; this.alloc(128);
    this.dcL = 0; this.dcR = 0; this.dcxL = 0; this.dcxR = 0; this.lowL = [0, 0]; this.lowR = [0, 0]; this.lim = 1; this.grDb = 0;
    // fields used by the guardrails / meters: created here so the processor keeps one stable shape (fast property access)
    this.mtr = { osc1: 0, osc2: 0, pure: 0, sub: 0, noise: 0, out: 0 }; this.bassRd = { note: -1, db: 0, add: 0 };
    this.uL = new Float32Array(1024); this.uR = new Float32Array(1024);
    this.xb = { osc1: new Float32Array(1024), osc2: new Float32Array(1024), sub: new Float32Array(1024), noise: new Float32Array(1024) }; this.eco = false; this.fxVoice = false; this.Pprev = null; this.meq = new ZMasterEQ(); this.glfoE = { env2: zPhState(), env3: zPhState() }; this.aS = { cr: new Float32Array(Z.KMAX + 2), ci: new Float32Array(Z.KMAX + 2), K: 0, f: 0, sig: '' }; this.nzR = new Float32Array(1024); this.pL = new Float32Array(1024); this.pR = new Float32Array(1024); this.pWr = new Float32Array(1024); this.pxSpec = []; this.pxPost = []; this.pxOps = []; this.xfmBuf = new Float32Array(1024); this.xwr = new Float32Array(1024); this.gpPrev = new Float32Array(1024);
    this.xFM = null; this.xSync = null; this.xSpec = null; this.xOps = { osc1: [], osc2: [] }; this.xDone = new Set(); this.xn = 128; this.pOps = [];
    this.pS = { cr: new Float32Array(520), ci: new Float32Array(520), K: 0, f: 110 }; this.uSt = new Float64Array(8); this.uPan = new Float64Array(8); this.uGn = new Float64Array(8); this.uPos = new Float64Array(8); this.duck = 1; this.duckDir = 0; this.pending = null; this.pendingSig = ''; this.sig = '';
    this.laL = new Float32Array(ZLA); this.laR = new Float32Array(ZLA); this.laW = 0; this.gCur = 1; this.gEnd = 1; this.gStep = 0; this.gHold = 0;
    this.led = { smooth: 0, alias: 0, trans: 0, level: 0, voices: 0 }; this.statusCount = 0; this.busy = 0; this.busyBlocks = 0; this.load = 0; this.loadF = 0; this.hot = 0;
    this.port.onmessage = (e) => this.onMsg(e.data);
  }
  alloc(n) {
    this.bufN = n; this.mixL = new Float32Array(n); this.mixR = new Float32Array(n); this.tmp = new Float32Array(n);
    this.envB = new Float32Array(n); this.hrB = new Float32Array(n);
    this.sL = {}; this.sR = {}; for (const k of ZROUTE.concat(['fx'])) { this.sL[k] = new Float32Array(n); this.sR[k] = new Float32Array(n); }
    this.vL = new Float32Array(n); this.vR = new Float32Array(n);
    this.fL = ZFKEYS.map(() => new Float32Array(n)); this.fR = ZFKEYS.map(() => new Float32Array(n));
    this.pos = { osc1: new Float64Array(n), osc2: new Float64Array(n), pure: new Float64Array(n) };
    this.jmp = { osc1: new Uint8Array(n), osc2: new Uint8Array(n), pure: new Uint8Array(n) };
    this.gpos = { osc1: new Float64Array(n), osc2: new Float64Array(n), pure: new Float64Array(n) };
    this.gjmp = { osc1: new Uint8Array(n), osc2: new Uint8Array(n), pure: new Uint8Array(n) };
  }
  // switches (on/off, types, routing, modes) change the signal path in one step; that step would click,
  // so the guardrail dips the output for ~4 ms, swaps the params at the bottom, and fades back in over 6 ms
  structSig(P) {
    const o = [P.fxOrder, P.sub && P.sub.on, P.pure && [P.pure.on, P.pure.mode, P.pure.sample, P.pure.morph && P.pure.morph.type, P.pure.morph2 && P.pure.morph2.type], P.guard && [P.guard.monobass, P.guard.limiter, P.guard.basslock]];
    for (const k of ['osc1', 'osc2']) { const c = P[k]; if (c) o.push(c.on, c.mode, c.warp, c.warp2, c.sample, c.uni && c.uni.style, c.uni && c.uni.snap, c.uni && c.uni.style === 'custom' && (c.uni.custom || []).join(','), c.srcOnly, c.x && [c.x.on, c.x.type, c.x.src], c.x2 && [c.x2.on, c.x2.type, c.x2.src]); }
    for (const k of ZFKEYS) { const F = P[k]; if (F) o.push(F.on, F.type, F.warp, F.prev, F.in && [F.in.osc1, F.in.osc2, F.in.pure, F.in.sub]); }
    for (const k of ['xpre', 'xcyc', 'xdrv', 'xtone', 'xcab', 'xblend', 'xdly', 'xrev', 'xflg']) { const X = P[k]; if (X) o.push(X.on, X.char, X.type, X.proc, X.mode, X.in && [X.in.osc1, X.in.osc2, X.in.pure]); }
    return JSON.stringify(o);
  }
  onMsg(m) {
    if (m.type === 'params') {
      const sig = this.structSig(m.params);
      if (this.params && sig !== this.sig && this.voices.some(v => v.active)) { this.pending = m.params; this.pendingSig = sig; if (this.duckDir !== -1 && this.duck > 0) this.duckDir = -1; if (this.duck <= 0) this.applyParams(m.params, sig); return; }
      this.pending = null; this.applyParams(m.params, sig);
    }
    else this.onMsg2(m);
  }
  applyParams(params, sig) {
    {
      this.params = params; this.sig = sig; this.pending = null; this.eco = !!(params.guard && params.guard.eco);
      for (const k of ['osc1', 'osc2']) { const c = params[k]; if (c) c._lk = (c.cards || ZLINE_DEF.cards).join(',') + '/' + (c.gaps || ZLINE_DEF.gaps).join(','); }
      const bl = !!(params.guard && params.guard.basslock); for (const k of ZFKEYS) if (params[k]) params[k]._bl = bl;
      const lfos = ZSRC.map(k => this.params[k].ph).concat([this.params.lfo1, this.params.lfo2, this.params.lfo3]); if (this.params.mk) for (const s of ZMSLOT) { const m = this.params.mk[s]; if (m && m.lfo) lfos.push(m.lfo); }
      for (const p of lfos) if (p && (p.kind === 'curve' || !p.kind)) { const b = zBuildLfo(p.points); p._tab = b.tab; p._travel = b.travel; }
      const groups = {};
      for (const c of (this.params.mods || [])) (groups[c.path] = groups[c.path] || { path: c.path, parts: c.path.split('.'), conns: [], semi: /\.semi$/.test(c.path) }).conns.push(c);
      this.modGroups = Object.values(groups);
      const VS = { env1: 1, env2: 1, env3: 1, vel: 1, key: 1, lfo1: 1, lfo2: 1, lfo3: 1 }, GT = /^(xblend|xdly|xrev|xflg|comp|meq|master)\b/;
      this.fxVoice = (this.params.mods || []).some(m => VS[m.src] && GT.test(m.path));
    }
  }
  onMsg2(m) {
    if (m.type === 'cards') { for (const id in m.cards) { const c = m.cards[id]; zCardRegister(id, c.name, c.m, c.p); } for (const v of this.voices) { v.osc1.key = 'x'; v.osc2.key = 'x'; } }
    else if (m.type === 'mw') this.mw = m.v;
    else if (m.type === 'pb') this.pb = m.v;
    else if (m.type === 'sample') this.samples[m.id] = m.data;
    else if (m.type === 'noteOn') this.noteOn(m.note, m.vel);
    else if (m.type === 'noteOff') this.noteOff(m.note);
    else if (m.type === 'panic') { for (const v of this.voices) { v.active = false; } this.stack = []; }
    else if (m.type === 'resetRun') { for (const k of ZSRC) this.g[k] = zPhState(); this.glfo = [null, zPhState(), zPhState(), zPhState()]; this.glfoE = { env2: zPhState(), env3: zPhState() }; }
  }
  noteOn(note, vel) {
    const P = this.params; if (!P) return;
    const PL = P.play || {}, mode = PL.mode || 'poly', glide = PL.glide || 0, mono = mode !== 'poly' || (PL.voices || 8) <= 1;
    const vc = P.velCurve || 0, vv = Math.pow(Math.max(0.001, vel / 127), Math.pow(2, -vc * 1.5));
    const heldBefore = this.stack.length > 0;
    this.stack = this.stack.filter(x => x.n !== note); this.stack.push({ n: note, v: vv });
    const gl = (glide > 0 && (PL.glideMode !== 'legato' || heldBefore)) ? glide : 0;
    if (mono) {
      const cur = this.voices.find(v => v.active && !v.dying && !v.released) || null;
      const top = this.monoTarget(PL);           // note priority decides which held note sounds
      if (cur && mode === 'legato') { if (top.n !== cur.note) cur.glideTo(top.n, gl); this.lastPitch = top.n; return; }
      if (top.n !== note) return;                 // a lower-priority note: remember it, keep sounding the current one
      // guardrail: retrigger the sounding voice in place (continuous phase) when every source is a synth shape;
      // sample playheads have to jump back to the start, so those get a fresh voice and an 8 ms crossfade instead
      const sampleSrc = (P.osc1.on && P.osc1.mode === 'sample') || (P.osc2.on && P.osc2.mode === 'sample') || (P.pure.on && P.pure.ph.mode !== 'run');
      const live = this.voices.filter(v => v.active && !v.dying).sort((a, b) => b.age - a.age);
      if (!sampleSrc && live.length) {
        const keep = live[0]; for (const v of live.slice(1)) { v.env.kill(); v.hr.kill(); v.dying = true; }
        keep.retrig(note, vv, ++this.age, gl);
        this.lastPitch = note; this.lastNote = note; this.lastF0 = 440 * Math.pow(2, (note - 69) / 12); return;
      }
      for (const v of this.voices) if (v.active && !v.dying) { v.env.kill(); v.hr.kill(); v.dying = true; }
      const from = cur ? cur.pitch : (this.lastPitch ?? null);
      const v = this.voices.find(x => !x.active) || this.voices.reduce((a, b) => a.age < b.age ? a : b);
      v.dying = false; v.start(note, vv, ++this.age, gl ? from : null, gl); if (P.guard.basslock) { v.osc1.phase = 0; v.osc2.phase = 0; v.subPh = 0; for (const k of ['osc1', 'osc2']) v.uni[k].forEach((t, u) => { t.phase = ((u + 1) * 0.618034) % 1; }); }
      this.lastPitch = note; this.lastNote = note; this.lastF0 = 440 * Math.pow(2, (note - 69) / 12); return;
    }
    // poly guardrail: the same note again while it still sounds (held or releasing) retriggers that voice in place instead of
    // stacking a second, phase-aligned copy on top (+6 dB spikes on fast bass repeats). Sample playheads must restart: crossfade.
    const same = this.voices.filter(v => v.active && !v.dying && v.note === note);
    if (same.length) {
      const sampleSrc = (P.osc1.on && P.osc1.mode === 'sample') || (P.osc2.on && P.osc2.mode === 'sample') || (P.pure.on && P.pure.ph.mode !== 'run');
      if (!sampleSrc) { const keep = same.sort((a, b) => b.age - a.age)[0]; for (const v of same) if (v !== keep) { v.env.kill(); v.hr.kill(); v.dying = true; } keep.released = false; keep.retrig(note, vv, ++this.age, 0); this.lastPitch = note; this.lastNote = note; this.lastF0 = 440 * Math.pow(2, (note - 69) / 12); return; }
      for (const v of same) { v.env.kill(); v.hr.kill(); v.dying = true; }
    }
    // poly: guardrail CPU budget + the playstyle voice count
    const nf = ZFKEYS.filter(k => P[k] && P[k].on).length;
    const nd = ['xcyc', 'xdrv', 'xcab'].filter(k => P[k] && P[k].on).length;
    // unison: every extra voice is another oscillator to render, so polyphony shrinks to keep the total in budget (~24 oscillators)
    let rv = 0; for (const k of ['osc1', 'osc2']) if (P[k].on) rv += Math.ceil(Math.min(this.eco ? 3 : 8, Math.max(1, (P[k].uni && P[k].uni.voices) || 1)) - 1e-6) * (P[k].mode === 'sample' ? 2 : 1);
    const bud = 24, uniCap = rv > 3 ? Math.max(1, Math.floor(bud / rv)) : 8;
    const cap = Math.min(PL.voices || 8, uniCap, Math.max(3, 8 - 2 * ((P.osc1.on && P.osc1.mode === 'sample') + (P.osc2.on && P.osc2.mode === 'sample')) - Math.floor((nf + nd) / 3)));
    if (uniCap < Math.min(PL.voices || 8, 8) && this.voices.filter(v => v.active && !v.dying).length >= uniCap) this.led.voices = 1;
    const act = this.voices.filter(v => v.active && !v.dying);
    const capL = this.loadF > 0.75 ? Math.max(1, Math.min(cap, act.length)) : cap;   // busy: no extra voices, a new note replaces the oldest
    if (act.length >= capL) { const old = act.sort((a, b) => (a.released === b.released ? a.age - b.age : a.released ? -1 : 1))[0]; old.env.kill(); old.hr.kill(); old.dying = true; this.led.voices = 1; }
    let v = this.voices.find(x => !x.active) || this.voices.reduce((a, b) => a.age < b.age ? a : b);
    v.dying = false; v.start(note, vv, ++this.age, gl && this.lastPitch != null ? this.lastPitch : null, gl); if (P.guard.basslock) { v.osc1.phase = 0; v.osc2.phase = 0; v.subPh = 0; for (const k of ['osc1', 'osc2']) v.uni[k].forEach((t, u) => { t.phase = ((u + 1) * 0.618034) % 1; }); }
    this.lastPitch = note; this.lastNote = note; this.lastF0 = 440 * Math.pow(2, (note - 69) / 12);
    // guardrail: at most 4 per-voice pure-sample instances
    const pp = this.voices.filter(x => x.active && x.pureOn && !x.pureKill && x !== v).sort((a, b) => a.age - b.age);
    if (pp.length >= 4) { pp[0].pureKill = true; this.led.voices = 1; }
  }
  monoTarget(PL) { const st = this.stack; if (!st.length) return null; if (PL.prio === 'low') return st.reduce((a, b) => b.n < a.n ? b : a); if (PL.prio === 'high') return st.reduce((a, b) => b.n > a.n ? b : a); return st[st.length - 1]; }
  // guardrail: when the audio thread is close to running out of time, fade out the oldest voice (released ones first)
  shed() {
    const act = this.voices.filter(v => v.active && !v.dying); if (act.length <= 1) return;
    const old = act.sort((a, b) => (a.released === b.released ? a.age - b.age : a.released ? -1 : 1))[0]; old.env.kill(); old.hr.kill(); old.dying = true; this.led.voices = 1;
  }
  noteOff(note) {
    const P = this.params, PL = (P && P.play) || {}, mono = (PL.mode || 'poly') !== 'poly' || (PL.voices || 8) <= 1;
    this.stack = this.stack.filter(x => x.n !== note);
    if (mono) {
      const cur = this.voices.find(v => v.active && !v.dying && !v.released);
      if (cur && this.stack.length) { const top = this.monoTarget(PL); if (top.n !== cur.note) cur.glideTo(top.n, PL.glide || 0); this.lastPitch = top.n; return; }  // fall back to a held note, no retrigger
      if (cur) cur.release(); return;
    }
    for (const v of this.voices) if (v.active && v.note === note && !v.released) v.release();
  }
  srcLen(src) {
    const P = this.params, c = P[src];
    if (src === 'pure' || c.mode === 'sample') { const s = this.samples[c.sample]; return s ? s.len : 0; }
    return -1; // shape
  }
  // filter graph: sources -> slots (inputs / chain from previous slot) -> mix. Unrouted sources go straight to the mix.
  route(VP, fs, n, f0, note, srcs, outL, outR, eat) {
    // eat: sources consumed by the FX chain (FX before FILT) — a filter fed by any of them takes the 'fx' source instead
    const used = { osc1: 0, osc2: 0, pure: 0, sub: 0, noise: 0, fx: 0 }, slots = ZFKEYS.map(k => VP[k]), mL = outL || this.mixL, mR = outR || this.mixR;
    const fin = F => { if (!eat) return F.in; const o = {}; let fx = false; for (const k of ZROUTE) { if (F.in[k]) { if (eat[k]) fx = true; else o[k] = true; } } if (fx) o.fx = true; return o; };
    const ins = slots.map(F => (F && F.on && F.in) ? fin(F) : null);
    for (const I of ins) if (I) for (const k in I) if (I[k]) used[k]++;
    for (const k of srcs) if (!used[k]) { const a = this.sL[k], b = this.sR[k]; for (let i = 0; i < n; i++) { mL[i] += a[i]; mR[i] += b[i]; } }
    let prevOk = false;
    for (let j = 0; j < 6; j++) {
      const F = slots[j]; if (!F || !F.on) { prevOk = false; continue; }
      const bL = this.fL[j], bR = this.fR[j]; let has = false; bL.fill(0); bR.fill(0);
      for (const k of srcs) if (ins[j] && ins[j][k]) { const g = 1 / used[k], a = this.sL[k], b = this.sR[k]; for (let i = 0; i < n; i++) { bL[i] += a[i] * g; bR[i] += b[i] * g; } has = true; }
      if (F.prev && prevOk) { const a = this.fL[j - 1], b = this.fR[j - 1]; for (let i = 0; i < n; i++) { bL[i] += a[i]; bR[i] += b[i]; } has = true; }
      if (!has) { prevOk = false; continue; }
      fs[j].process(F, bL, bR, n, f0, note); prevOk = true;
      const nx = slots[j + 1], consumed = j < 5 && nx && nx.on && nx.prev;
      if (!consumed) for (let i = 0; i < n; i++) { mL[i] += bL[i]; mR[i] += bR[i]; }
    }
  }
  // FX before FILT: the chain eats its IN sources and hands the result to the filters as 'fx'. FILT before FX: it processes the voice after the filters (sub stays clean).
  voiceOut(VP, dist, fs, n, f0, note, vel, srcs) {
    if (!dist.active(VP)) { this.route(VP, fs, n, f0, note, srcs); return; }
    const co = zFxCoefs(VP, f0), mL = this.mixL, mR = this.mixR;
    if ((VP.fxOrder || 'fx') === 'fx') {
      const pin = (VP.xpre && VP.xpre.in) || { osc1: true, osc2: true, pure: true }, eat = {}, fL = this.sL.fx, fR = this.sR.fx; fL.fill(0); fR.fill(0); let any = false;
      for (const k of srcs) if (k !== 'sub' && pin[k]) { eat[k] = true; any = true; const a = this.sL[k], b = this.sR[k]; for (let i = 0; i < n; i++) { fL[i] += a[i]; fR[i] += b[i]; } }
      if (!any) { this.route(VP, fs, n, f0, note, srcs); return; }
      dist.process(VP, co, fL, fR, n, f0, vel);
      this.route(VP, fs, n, f0, note, srcs.filter(k => !eat[k]).concat(['fx']), null, null, eat);
    } else {
      const vL = this.vL, vR = this.vR; vL.fill(0); vR.fill(0);
      const subRouted = ZFKEYS.some(k => VP[k] && VP[k].on && VP[k].in && VP[k].in.sub), hasSub = srcs.includes('sub') && !subRouted;
      this.route(VP, fs, n, f0, note, hasSub ? srcs.filter(k => k !== 'sub') : srcs, vL, vR);
      dist.process(VP, co, vL, vR, n, f0, vel);
      for (let i = 0; i < n; i++) { mL[i] += vL[i]; mR[i] += vR[i]; }
      if (hasSub) { const a = this.sL.sub, b = this.sR.sub; for (let i = 0; i < n; i++) { mL[i] += a[i]; mR[i] += b[i]; } }
    }
  }
  // pure morph lanes (GLIDE mode only: they work on the spectral reader)
  pureOps(VP) {
    const pc = VP.pure, out = this.pOps; out.length = 0; if (pc.mode === 'tape') return out;
    for (const k of ['morph', 'morph2']) { const M = pc[k]; if (M && M.type && M.type !== 'none') out.push({ t: M.type, a: Math.min(1, Math.max(0, M.a ?? 0.5)), b: Math.min(1, Math.max(0, M.b ?? 0.5)), smp: M.smp || '' }); }
    return out;
  }
  // cross lanes on the Pure sample: spectral modes go into the glide reader, the rest run on its output
  pureCross(VP, v, done, n, spec, post) {
    const pc = VP.pure; spec.length = 0; post.length = 0;
    for (let li = 0; li < 2; li++) {
      const X = pc[li ? 'x2' : 'x']; if (!X || !X.on) continue;
      let from = X.src && X.src !== 'auto' ? X.src : (VP.osc1.on ? 'osc1' : 'osc2');
      if (from === 'pure' || !(VP[from] && VP[from].on)) continue;
      const buf = done.has(from) ? this.xb[from] : v.xprev[from], t = X.type || 'cross', a = Math.min(1, Math.max(0, X.a ?? 0.5)), b = Math.min(1, Math.max(0, X.b ?? 0.5));
      if (ZXSPEC[t]) { if (pc.mode === 'tape') continue; v.glide.feedX(li, buf, n); spec.push({ t, a, b, x: true, ring: li }); }
      else post.push({ t, a, b, buf, from, lane: li ? '2' : '' });
    }
  }
  pureXPost(v, ops, L, R, n, cw) {
    const own = [];
    for (const op of ops) {
      if (op.t === 'ring' || op.t === 'impose' || op.t === 'cycles') { own.push(op); continue; }
      const s = op.buf, a = op.a, b = op.b; let rm = 0; for (let i = 0; i < n; i++) rm += s[i] * s[i]; const nrm = 0.5 / (Math.sqrt(rm / n) + 1e-6);
      const S = v.pxs[op.lane] || (v.pxs[op.lane] = { L: new Float32Array(8192), R: new Float32Array(8192), w: 0, rd: 0, rd0: 0, fade: 1, per: 200, cnt: 0, lp: 0, last: 0 }), M = 8191;
      if (op.t === 'fm') {   // audio-rate delay modulation = phase modulation of the sample by the source
        const D = 1 + a * a * 0.002 * ZSR;
        for (let i = 0; i < n; i++) { S.L[S.w] = L[i]; S.R[S.w] = R[i]; const m = Math.max(-1, Math.min(1, s[i] * nrm)), d = D * (1 + m * (0.4 + b * 0.6)), rp = S.w - d, i0 = Math.floor(rp), f = rp - i0, j0 = i0 & M, j1 = (i0 + 1) & M; L[i] = S.L[j0] + (S.L[j1] - S.L[j0]) * f; R[i] = S.R[j0] + (S.R[j1] - S.R[j0]) * f; S.w = (S.w + 1) & M; }
      } else if (op.t === 'sync') {   // every source cycle replays the last stretch of the sample: it sings at the source's pitch
        const sw = (op.from === 'osc1' || op.from === 'osc2') ? v[op.from].wr : null, kz = 1 - Math.exp(-TWO_PI * 400 / ZSR), XF = 48;
        for (let i = 0; i < n; i++) {
          S.L[S.w] = L[i]; S.R[S.w] = R[i]; S.cnt++;
          let wrap; if (sw) wrap = sw[i] >= 0; else { S.lp += (s[i] - S.lp) * kz; wrap = S.last <= 0 && S.lp > 0; S.last = S.lp; }
          if (wrap && S.cnt > 8) { S.per = S.cnt; S.cnt = 0; const G = Math.max(32, Math.min(4000, Math.round(S.per * (1 + b * 3)))); S.rd0 = S.rd; S.rd = S.w - G; S.fade = 0; }
          const j = S.rd & M, j0 = S.rd0 & M; let yl = S.L[j], yr = S.R[j];
          if (S.fade < 1) { S.fade = Math.min(1, S.fade + 1 / XF); yl = S.L[j0] * (1 - S.fade) + yl * S.fade; yr = S.R[j0] * (1 - S.fade) + yr * S.fade; S.rd0++; }
          S.rd++; L[i] = L[i] * (1 - a) + yl * a; R[i] = R[i] * (1 - a) + yr * a; S.w = (S.w + 1) & M;
        }
      }
    }
    if (own.length) this.crossPost(own, v, 'pure', { wr: cw }, L, R, n);
  }
  // the cross ops of one osc (lanes switched to cross whose source is playing)
  crossOps(VP, src) {
    const c = VP[src], out = this.xOps[src]; out.length = 0;
    if (!((c.x && c.x.on) || (c.x2 && c.x2.on))) return out;
    for (const n of ['', '2']) {
      const X = c['x' + n]; if (!X || !X.on) continue;
      let from = X.src && X.src !== 'auto' ? X.src : (src === 'osc1' ? 'osc2' : 'osc1');
      if (from === src) continue;
      if (!(VP[from] && VP[from].on)) { if (!X.src || X.src === 'auto') { if (!VP.pure.on) continue; from = 'pure'; } else continue; }
      out.push({ t: X.type || 'cross', a: Math.min(1, Math.max(0, X.a ?? 0.5)), b: Math.min(1, Math.max(0, X.b ?? 0.5)), from, lane: n, S: null });
    }
    return out;
  }
  // which osc renders first: a source before the osc that crosses from it
  crossOrder(VP) {
    const o1 = VP.osc1, o2 = VP.osc2; if (!((o1.x && o1.x.on) || (o1.x2 && o1.x2.on) || (o2.x && o2.x.on) || (o2.x2 && o2.x2.on))) return ZORDER12;
    const has = (a, b) => VP[a].on && ['', '2'].some(n => { const X = VP[a]['x' + n]; return X && X.on && ((X.src && X.src !== 'auto' ? X.src : (a === 'osc1' ? 'osc2' : 'osc1')) === b); });
    return has('osc1', 'osc2') && !has('osc2', 'osc1') ? ZORDER21 : ZORDER12;
  }
  // sub / noise as spectral sources: the sub is a sine (+ 3rd with round); noise is a dense random-phase spectrum
  // in its colour, re-rolled every ~60 ms so it keeps moving like noise does
  auxSpec(VP, v, from, n) {
    const S = this.aS, PC = ZPHASES.c, PSn = ZPHASES.s;
    if (from === 'sub') { const rd = VP.sub.round || 0; S.cr.fill(0, 0, 5); S.ci.fill(0, 0, 5); S.cr[1] = PC[1]; S.ci[1] = PSn[1]; S.cr[3] = rd * 0.3 * PC[3]; S.ci[3] = rd * 0.3 * PSn[3]; S.K = 3; S.f = v.subHz || 55; S.sig = 'sub' + Math.round(rd * 20); return S; }
    const N = VP.noise, col = ZNCOL[N.color] || 0, tone = N.tone || 0, f = 40, K = Math.min(Z.KMAX, Math.floor(0.45 * ZSR / f));
    v.nzT += n; if (v.nzT > 0.06 * ZSR) { v.nzT = 0; v.nzSeed = (v.nzSeed + 1) % 100000; }
    for (let k = 1; k <= K; k++) {
      const hz = k * f; let e = col === 1 ? 1 / Math.sqrt(k) : col === 2 ? 1 / k : col === 3 ? Math.sqrt(k / K) : 0.35;
      if (tone < -0.02) { const fc = 20000 * Math.pow(150 / 20000, -tone); e /= Math.sqrt(1 + (hz / fc) * (hz / fc)); } else if (tone > 0.02) { const fc = 20 * Math.pow(400, tone); e *= hz / Math.sqrt(hz * hz + fc * fc); }
      const p = zHash(k * 7907 + v.nzSeed * 131 + 11) * TWO_PI; S.cr[k] = e * Math.cos(p); S.ci[k] = e * Math.sin(p);
    }
    S.K = K; S.f = f; S.sig = 'nz' + col + Math.round(tone * 20) + '@' + v.nzSeed; return S;
  }
  // the Pure sample as a spectral source: its harmonic envelope at the current playhead
  pureSpec(VP, v) {
    const pc = VP.pure, smp = this.samples[pc.sample]; if (!smp) return null;
    const posN = pc.ph.mode === 'run' ? this.gpos.pure[0] : v.pPos, pe = Math.min(smp.F - 1.001, Math.max(0, posN * (smp.len - 1) / Z.H)), fi = Math.floor(pe);
    const f0 = smp.f0[fi] > 30 ? smp.f0[fi] : 110, binHz = smp.sr / Z.N, B = Z.B, S = this.pS, PC = ZPHASES.c, PSn = ZPHASES.s; let K = 0;
    for (let k = 1; k <= Z.KMAX; k++) { const b = k * f0 / binHz; if (b >= B - 2) break; const bi = Math.floor(b), bt = b - bi, e = smp.envT[fi * B + bi] + (smp.envT[fi * B + bi + 1] - smp.envT[fi * B + bi]) * bt; S.cr[k] = e * PC[Math.min(k, PC.length - 1)]; S.ci[k] = e * PSn[Math.min(k, PSn.length - 1)]; K = k; }
    S.K = K; S.f = f0; S.sig = pc.sample + '@' + fi; return S;
  }
  // set up spectral / FM / sync for one osc before it renders; returns the post-render ops (ring, cycles, impose)
  crossPrep(VP, src, v, freq, baseHz, done) {
    this.xSpec = null; this.xFM = null; this.xSync = null;
    const ops = this.crossOps(VP, src); if (!ops.length) return null;
    const spec = [], post = []; let key = '';
    for (const op of ops) {
      const from = op.from, osrc = from === 'osc1' || from === 'osc2', sbuf = from === 'pure' ? (VP.pure.ph.mode === 'run' ? this.gpPrev : v.xprev.pure) : (done.has(from) ? this.xb[from] : v.xprev[from]);
      op.buf = sbuf;
      if (ZXSPEC[op.t]) {
        let sig;
        if (from === 'pure') { const S = this.pureSpec(VP, v); if (!S) continue; op.S = { cr: S.cr, ci: S.ci, K: S.K, f: S.f }; sig = S.sig; }
        else if (!osrc) { const S = this.auxSpec(VP, v, from, this.xn); op.S = { cr: S.cr.slice(0, S.K + 2), ci: S.ci.slice(0, S.K + 2), K: S.K, f: S.f }; sig = S.sig; }
        else { const t = v[from]; if (!t.hK) continue; op.S = { cr: t.hcr, ci: t.hci, K: t.hK, f: t.hf }; sig = t.key + '@' + Math.round(t.hf); }
        spec.push(op); key += '|X' + op.t + Math.round(op.a * 200) + '.' + Math.round(op.b * 200) + sig;
      } else if (op.t === 'fm') {
        // modulator: the source, normalised and (B) softened; guardrail: depth shrinks on high notes and with a high source
        const fS = from === 'pure' ? 1500 : from === 'noise' ? 4000 : from === 'sub' ? v.subHz : baseHz * Math.pow(2, this.oscSemis(VP, from, v.pitch) / 12);
        let d = op.a * op.a * 1.2 * Math.min(1, Math.sqrt(500 / Math.max(20, freq)));
        const resMax = 0.3 * ZSR; if ((TWO_PI * d + 1) * fS > resMax) d = Math.max(0, (resMax / fS - 1) / TWO_PI);
        let rm = 0; for (let i = 0; i < this.xn; i++) rm += sbuf[i] * sbuf[i]; const nrm = 1 / (Math.sqrt(rm / this.xn) * 1.414 + 1e-4);
        const st = v.xs[src + op.lane + 'fm'] || (v.xs[src + op.lane + 'fm'] = { lp: 0 }), k = 1 - Math.exp(-TWO_PI * (200 + 18000 * (1 - op.b) * (1 - op.b)) / ZSR), B = this.xfmBuf;
        for (let i = 0; i < this.xn; i++) { st.lp += (sbuf[i] * nrm - st.lp) * k; B[i] = st.lp; }
        this.xFM = { buf: B, d, res: (TWO_PI * d + 1) * fS };
      } else if (op.t === 'sync') {
        let wr;
        if (!osrc) {   // no oscillator to follow: upward zero crossings of the (low-passed) source
          const st = v.xs[src + 'syz'] || (v.xs[src + 'syz'] = { lp: 0, last: 0, gap: 0 }), k = 1 - Math.exp(-TWO_PI * 400 / ZSR); wr = this.xwr;
          for (let i = 0; i < this.xn; i++) { st.lp += (sbuf[i] - st.lp) * k; st.gap++; wr[i] = (st.last <= 0 && st.lp > 0 && st.gap > ZSR / 1500) ? 0 : -1; if (wr[i] === 0) st.gap = 0; st.last = st.lp; }
        } else wr = v[from].wr;
        this.xSync = { wr, soft: Math.max(2, Math.round((0.05 + op.b * op.b * 3) * 0.001 * ZSR)), win: 1 - op.a };
      } else post.push(op);
    }
    if (spec.length) this.xSpec = { ops: spec, key };
    return post.length ? post : null;
  }
  // ring / AM, cycle interleave, impose: on the osc's output (mono x, or stereo x + x2)
  crossPost(ops, v, src, carrier, x, x2, n) {
    for (const op of ops) {
      const s = op.buf, a = op.a, b = op.b, st = v.xs[src + op.lane + op.t] || (v.xs[src + op.lane + op.t] = { e: 0, pk: 1e-4, w: 0, seg: 0, cnt: 0, lp: 0, last: 0, rs: 1e-4, rx: 1e-4 });
      let rm = 0; for (let i = 0; i < n; i++) rm += s[i] * s[i]; const srms = Math.sqrt(rm / n) + 1e-6;
      if (op.t === 'ring') {   // B = AM offset: 0 ring mod (sum/difference tones) … 1 amplitude mod
        const nrm = 0.707 / srms, gc = 1 / Math.sqrt(b * b + (1 - b) * (1 - b) * 0.5);
        for (let i = 0; i < n; i++) { const m = 1 - a + a * (b + (1 - b) * s[i] * nrm) * gc; x[i] *= m; if (x2) x2[i] *= m; }
      } else if (op.t === 'impose') {   // the source's loudness contour gates the carrier (B = speed)
        const tau = 0.001 + b * b * 0.2, k = 1 - Math.exp(-1 / (tau * ZSR)), kd = Math.exp(-1 / (2 * ZSR));
        for (let i = 0; i < n; i++) { st.e += (Math.abs(s[i]) - st.e) * k; st.pk = Math.max(st.e, st.pk * kd, 1e-4); const m = 1 - a + a * st.e / st.pk; x[i] *= m; if (x2) x2[i] *= m; }
      } else if (op.t === 'cycles') {   // alternate N carrier cycles with N source cycles (CDP distort interact · interleave)
        const N = 1 + Math.round(b * 7), cw = carrier.wr, sw = (op.from === 'osc1' || op.from === 'osc2') ? v[op.from].wr : null, kz = 1 - Math.exp(-TWO_PI * 400 / ZSR), kw = 1 / 48;
        let rx = 0; for (let i = 0; i < n; i++) rx += x[i] * x[i]; st.rx += (Math.sqrt(rx / n) - st.rx) * 0.3; st.rs += (srms - st.rs) * 0.3;
        const sc = st.rx / Math.max(1e-5, st.rs);
        for (let i = 0; i < n; i++) {
          let swr = false; if (sw) swr = sw[i] >= 0; else { st.lp += (s[i] - st.lp) * kz; swr = st.last <= 0 && st.lp > 0; st.last = st.lp; }
          if (st.seg === 0 && cw[i] >= 0 && ++st.cnt >= N) { st.seg = 1; st.cnt = 0; } else if (st.seg === 1 && swr && ++st.cnt >= N) { st.seg = 0; st.cnt = 0; }
          st.w += ((st.seg ? 1 : 0) - st.w) * kw; const w = st.w * a, add = s[i] * sc * w;
          x[i] = x[i] * (1 - w) + add; if (x2) x2[i] = x2[i] * (1 - w) + add;
        }
      }
    }
  }
  // unison plan for one osc of one voice: fills uSt (semitone offsets), uPan, uGn; returns the number of voices to render
  uniPlan(VP, src, v, f0) {
    const U = VP[src].uni; if (!U) return 1;
    const Nf = Math.min(this.eco ? 3 : 8, Math.max(1, U.voices || 1)), M = Math.ceil(Nf - 1e-6); if (M <= 1) return 1;   // eco: at most 3 unison voices (polyphony is kept)
    const st = this.uSt, pn = this.uPan, gn = this.uGn, ps = this.uPos, style = U.style || 'unison', uni = style === 'unison', bl = VP.guard.basslock;
    const det = Math.min(1, Math.max(0, U.detune ?? 0.3)), spr = Math.min(1, Math.max(0, U.spread ?? 0.6));
    // detune / pan positions: symmetric, voice 1 nearest the centre (exactly centre with bass lock)
    // voice 1 sits in the centre (in tune, mono-safe); the others fan out in pairs, so growing the voice count stays balanced
    const ORD = ZUNI_ORDER; for (let u = 0; u < M; u++) ps[u] = ORD[u];
    const L = uni ? null : style === 'custom' ? (U.custom && U.custom.length ? U.custom : [0]) : (ZUNI_STYLES[style] || [0]);
    const cents = det * det * (uni ? 50 : 14), w = Math.min(1, Math.max(0, (140 - f0) / 40));
    let gs = 0;
    for (let u = 0; u < M; u++) {
      let iv = 0;
      if (L) { iv = L[u % L.length] + 12 * Math.floor(u / L.length); if (U.snap === 'adjust') iv = zSnapNote(v.target + iv, VP.scale) - v.target; }
      let c = ps[u] * cents;
      if (bl && c) { const df = 110 * (Math.pow(2, Math.abs(c) / 1200) - 1); c = Math.sign(c) * Math.min(100, 1200 * Math.log2(1 + df / Math.max(20, f0))); }   // bass lock: detune in Hz (same beat rate on every note)
      st[u] = iv + c / 100;
      pn[u] = Math.max(-1, Math.min(1, ps[u] * spr));
      let g = Math.min(1, Math.max(0, Nf - u)); if (bl && uni && u > 0) g *= 1 - 0.5 * w;   // bass lock: detuned copies step back on low notes
      gn[u] = g; gs += g * g;
    }
    const nrm = 1 / Math.sqrt(Math.max(1e-9, gs)); for (let u = 0; u < M; u++) gn[u] *= nrm;   // guardrail: same loudness at any voice count
    return M;
  }
  // osc tuning in semitones; with bass lock, modulation of pitch is scaled down on low notes (vibrato can't smear a bass)
  oscSemis(VP, src, pitch) {
    const c = VP[src]; let st = (c.oct || 0) * 12 + (c.semi || 0) + (c.fine || 0) / 100;
    if (VP.guard.basslock) { const r = this.params[src], st0 = (r.oct || 0) * 12 + (r.semi || 0) + (r.fine || 0) / 100; if (st !== st0) st = st0 + (st - st0) * (0.25 + 0.75 * Math.min(1, Math.max(0, (pitch - 24) / 12))); }
    return st;
  }
  // bass lock · fundamental guard: below ~140 Hz, if the fundamental falls well under the 2nd/3rd harmonic, top it back up in phase
  fundGuard(osc, buf, n, f0) {
    const g = osc.fg, w = Math.min(1, Math.max(0, (140 - f0) / 40));
    if (w <= 0) { g[6] = 0; return null; }
    const inc = osc.incB, kk = Math.min(0.5, inc * 0.5); let ph = osc.ph0;
    let c1 = g[0], s1 = g[1], c2 = g[2], s2 = g[3], c3 = g[4], s3 = g[5];
    const m1 = 2 * Math.hypot(c1, s1), ref = 2 * Math.max(Math.hypot(c2, s2), Math.hypot(c3, s3));
    const want = ref * 0.6, tgt = m1 < want ? Math.min(ref, (want - m1) * w) : 0, a0 = g[6], a1 = a0 + (tgt - a0) * 0.25;
    const uc = m1 > 1e-5 ? 2 * c1 / m1 : 0, us = m1 > 1e-5 ? 2 * s1 / m1 : 1;
    for (let i = 0; i < n; i++) {
      const j = (ph * 4096) | 0, sn = ZT[j & 4095], cs = ZT[(j + 1024) & 4095], j2 = j * 2, j3 = j * 3, x = buf[i];
      c1 += (x * cs - c1) * kk; s1 += (x * sn - s1) * kk;
      c2 += (x * ZT[(j2 + 1024) & 4095] - c2) * kk; s2 += (x * ZT[j2 & 4095] - s2) * kk;
      c3 += (x * ZT[(j3 + 1024) & 4095] - c3) * kk; s3 += (x * ZT[j3 & 4095] - s3) * kk;
      buf[i] = x + (a0 + (a1 - a0) * (i + 1) / n) * (uc * cs + us * sn);
      ph += inc; if (ph >= 1) ph -= 1;
    }
    g[0] = c1; g[1] = s1; g[2] = c2; g[3] = s2; g[4] = c3; g[5] = s3; g[6] = a1;
    return { m1, ref, add: a1 };
  }
  // cheap peak meters per source (every 4th sample), read by the UI to light panels up as they work
  meterSrcs(srcs, n) {
    const M = this.mtr;
    for (const k of srcs) { const a = this.sL[k], b = this.sR[k]; if (!a) continue; let pk = M[k] || 0; for (let i = 0; i < n; i += 4) { const x = Math.abs(a[i]) + Math.abs(b[i]); if (x > pk) pk = x; } M[k] = pk; }
  }
  lfoVal(L, st, n, moving, bpm) {
    if (L.once && Math.abs(st.tot) >= 1) { st.tot = 0.999999; st.done = true; }
    const v = zPhVal(L, st.tot);
    if (moving && !st.done) st.tot += zPhCps(L, 1, bpm) * n / ZSR;
    return v;
  }
  // one mod slot's value in its current kind (env / lfo / seq / arp); st = its playhead state
  slotVal(P, s, kind, O, st, n, moving, o) {
    if (kind === 'lfo') return this.lfoVal(O, st, n, moving, P.bpm || 120);
    return zSeqVal(O, st, n, moving, P.bpm || 120, kind === 'arp', o, s);
  }
  globalVals(P, n) {
    const g = {}; const M = P.macros || [];
    for (let i = 0; i < 4; i++) { const m = M[i]; g['m' + (i + 1)] = m ? (m.min ?? 0) + m.v * ((m.max ?? 1) - (m.min ?? 0)) : 0; }
    this.mwS += (this.mw - this.mwS) * (1 - Math.exp(-n / (Math.max(0.001, P.mwSmooth ?? 0.03) * ZSR))); g.mw = this.mwS;
    this.pbS += (this.pb - this.pbS) * (1 - Math.exp(-n / (0.008 * ZSR))); g.pb = (this.pbS + 1) / 2;
    const PS = this.Pprev || P;   // slot settings (rates, times…) can themselves be modulated: last block's modulated values
    for (const s of ZMSLOT) {
      const kind = zSlotKind(P, s); if (kind === 'env') continue;
      const O = zSlotObj(PS, s, kind) || zSlotObj(P, s, kind); if (!O || O.mode !== 'run') continue;
      g[s] = this.slotVal(P, s, kind, O, s[0] === 'l' ? this.glfo[+s[3]] : this.glfoE[s], n, true, g);
    }
    const I = P.inv; if (I) for (const k in I) if (I[k] && g[k] !== undefined) g[k] = 1 - g[k];
    return g;
  }
  voiceVals(v, P, n, gv) {
    const o = Object.assign({}, gv);
    o.env1 = v.env.v; o.note = v.note;
    const PS = v.VPprev || P;
    for (const s of ZMSLOT) {
      const kind = zSlotKind(P, s), O = zSlotObj(PS, s, kind) || zSlotObj(P, s, kind); if (!O) continue;
      const isL = s[0] === 'l';
      if (kind === 'env') {
        const E = isL ? v.menvL[+s[3]] : s === 'env2' ? v.menv2 : v.menv3;
        if (O.retrig && !v.released) { const si = v.stepPrev[O.retrig]; if (si !== undefined && si !== v.stepSeen[s]) { if (v.stepSeen[s] !== undefined) E.on(false); v.stepSeen[s] = si; } }   // restart on each step of a seq / arp
        E.run(this.scratch, n, O); o[s] = E.v; continue;
      }
      if (O.mode === 'run') continue;
      o[s] = this.slotVal(P, s, kind, O, isL ? v.lfo[+s[3]] : v.lfoE[s], n, O.mode === 'trigger' || v.released, o);
    }
    for (const s of ZMSLOT) if (o[s + '_i'] !== undefined) v.stepPrev[s] = o[s + '_i'];
    o.vel = v.vel; o.velr = v.vel; o.note = v.note; o.key = Math.min(1, Math.max(0, 0.5 + (v.note - (P.keyC ?? 60)) / (P.keyR ?? 48)));
    const I = P.inv; if (I) for (const k of ['env1', 'env2', 'env3', 'lfo1', 'lfo2', 'lfo3', 'vel', 'key']) if (I[k] && o[k] !== undefined && !(k in gv)) { o[k] = 1 - o[k]; if (o[k + '_st'] !== undefined) o[k + '_st'] = -o[k + '_st']; }
    v.vals = o; return o;
  }
  phaseFor(src, st, n, pos, jmp, moving, PM, vals) {
    const P = PM || this.params, c = P[src], p = c.ph, len = this.srcLen(src);
    const lenSec = len > 0 ? len / ZSR : 1;
    const cps = zPhCps(p, lenSec, P.bpm || 120);
    const thr = len > 0 ? Math.max(0.0005, 0.02 * ZSR / len) : 0.05;
    const g = 1 - Math.exp(-1 / (0.003 * ZSR));
    const D = p.drive;
    if (D && vals && vals[D] !== undefined) {
      const sk = ZMSLOT.includes(D) ? zSlotKind(P, D) : '';
      if (D === 'key' || D === 'vel' || sk === 'seq' || sk === 'arp') zDriveSec(st, p, D, sk, vals, cps, n, pos, jmp, P.guard.smooth, thr, g);
      else zDrive(st, p, p.drc ? zRc(p.drc, vals[D]) : vals[D], n, pos, jmp, P.guard.smooth, thr, g);
    }
    else zAdvance(st, p, cps, n, pos, jmp, moving, P.guard.smooth, thr, g);
  }
  process(inputs, outputs) {
    const t0 = ZNOW();
    const r = this._process(outputs);
    const dt = ZNOW() - t0; this.busy += dt; this.busyBlocks++;
    // fast load estimate (~150 ms) for the adaptive CPU guardrail
    const bl = dt / (outputs[0][0].length / ZSR * 1000); if (Number.isFinite(bl)) this.loadF += (Math.min(3, bl) - this.loadF) * 0.02;
    if (this.loadF > 0.92 && ++this.hot > 40) { this.hot = 0; this.shed(); } else if (this.loadF < 0.8) this.hot = 0;
    return r;
  }
  _process(outputs) {
    const out = outputs[0], OL = out[0], OR = out[1] || out[0], n = OL.length;
    if (n !== this.bufN) this.alloc(n);
    if (this.pending && this.duck <= 0) this.applyParams(this.pending, this.pendingSig);
    if (this.pending && this.duckDir !== -1) this.duckDir = -1;
    const P0 = this.params;
    if (!P0) { OL.fill(0); OR.fill(0); return true; }
    if (this.scratch.length < n) this.scratch = new Float32Array(n);
    const mixL = this.mixL, mixR = this.mixR; mixL.fill(0); mixR.fill(0);
    // modulation: global sources (macros, mod wheel, Run LFOs) shape the global params
    const gv = this.globalVals(P0, n); this.gvals = gv;
    const P = zApplyMods(P0, this.modGroups, gv); this.Pprev = P;
    // global (Run) playheads
    for (const src of ZSRC) if (P[src].ph.mode === 'run') this.phaseFor(src, this.g[src], n, this.gpos[src], this.gjmp[src], true, P, gv);
    let gate = 0, hrGate = 0, newestV = null;
    for (const v of this.voices) {
      if (!v.active) continue;
      const VP = zApplyMods(P0, this.modGroups, this.voiceVals(v, P0, n, gv)); v.VPprev = VP; if (!newestV || v.age >= newestV.age) newestV = v;
      const E = VP.env, velS = (VP.play && VP.play.velAmp != null) ? VP.play.velAmp : (VP.velSens ?? 0.5);
      v.env.run(this.envB, n, E); v.hr.run(this.hrB, n, E);
      const vg = (1 - velS) + velS * v.vel;
      const anyHR = ZSRC.some(k => P[k].on && P[k].trig === 'hitrun');
      if (v.env.st === 0 && (!anyHR || v.dying || (v.hrStarted && v.hr.st === 0))) {
        // guardrail: the voice's own filters / drive / cab still ring — let them die out (30 ms, silent input) instead of cutting them off
        const ring = ZFKEYS.some(k => VP[k] && VP[k].on) || v.dist.active(VP);
        if (!ring || v.tailT > 0.03 * ZSR) { v.active = false; v.tailT = 0; continue; }
        v.tailT += n; v.dying = true;
      } else v.tailT = 0;
      gate = Math.max(gate, this.envB[n - 1] * vg); hrGate = Math.max(hrGate, this.hrB[n - 1] * vg);
      if (v.gDur > 0 && v.gT < 1) { v.gT = Math.min(1, v.gT + n / (ZSR * v.gDur)); v.pitch = v.gFrom + (v.target - v.gFrom) * zCurve(v.gT, -((VP.play && VP.play.slope) ?? 0.5) * 6); } else v.pitch = v.target;
      const pbr = VP.pbRange ?? 2, pbs = (VP.pbScale && VP.scale && VP.scale.on) ? zScaleBend(v.target, this.pbS * pbr, VP.scale) : this.pbS * pbr;
      const baseHz = 440 * Math.pow(2, (zTune(VP.tuning, v.pitch) + pbs - 69) / 12), srcs = [];
      for (const k of ZROUTE) { this.sL[k].fill(0); this.sR[k].fill(0); }
      const done = this.xDone; done.clear(); this.xn = n;
      // sub and noise render first, so they can feed this block's cross lanes
      if (VP.sub.on && VP.sub.level >= 0) {
        const c1 = VP.osc1, f = baseHz * Math.pow(2, (c1.oct || 0) + (c1.semi || 0) / 12 - (VP.sub.oct || 1)), inc = f / ZSR, lv = VP.sub.level * vg * 0.5, rd = VP.sub.round || 0;
        const lp = v.lv.sub ?? lv; v.lv.sub = lv; const SL = this.sL.sub, SR = this.sR.sub, xb = this.xb.sub, xp = v.xprev.sub; v.subHz = f;
        for (let i = 0; i < n; i++) { v.subPh += inc; if (v.subPh >= 1) v.subPh -= 1; const ph = TWO_PI * v.subPh; xb[i] = xp[i] = Math.sin(ph) + rd * 0.3 * Math.sin(3 * ph); }
        done.add('sub');
        if (!VP.sub.srcOnly) { srcs.push('sub'); for (let i = 0; i < n; i++) { const x = xb[i] * this.envB[i] * (lp + (lv - lp) * (i + 1) / n); SL[i] += x; SR[i] += x; } }
      }
      if (VP.noise && VP.noise.on && (VP.noise.level > 0 || VP.noise.srcOnly)) {
        const N = VP.noise, col = ZNCOL[N.color] || 0, tone = Math.max(-1, Math.min(1, N.tone || 0)), xb = this.xb.noise, xp = v.xprev.noise, R = this.nzR;
        // tone: below centre a low-pass (20 kHz → 150 Hz), above it a high-pass (20 Hz → 8 kHz); the loss is made back up (level-matched)
        let tone2 = tone; if (N.track) { const fc0 = tone < 0 ? 20000 * Math.pow(150 / 20000, -tone) : 20 * Math.pow(400, tone), fc = Math.min(20000, Math.max(20, fc0 * Math.pow(2, (v.pitch - 60) / 12 * N.track))); tone2 = tone < 0 ? -Math.log(fc / 20000) / Math.log(150 / 20000) : Math.log(fc / 20) / Math.log(400); tone2 = Math.max(-1, Math.min(1, tone2)); }
        const a = zNoiseA(tone2), tg = (tone2 + 1) * 10, ti = Math.min(19, Math.floor(tg)), tf = tg - ti, G = ZNOISEG[col], comp = G[ti] + (G[ti + 1] - G[ti]) * tf;
        const wd = Math.max(0, Math.min(1, N.width ?? 0.5)) * Math.PI / 2, cw = Math.cos(wd), sw = Math.sin(wd), z1 = v.nz, z2 = v.nz2;
        for (let i = 0; i < n; i++) {
          let x1 = z1.next(col), x2 = z2.next(col);
          if (tone < -0.02) { z1.lp += (x1 - z1.lp) * a; z2.lp += (x2 - z2.lp) * a; x1 = z1.lp; x2 = z2.lp; }
          else if (tone > 0.02) { z1.lp += (x1 - z1.lp) * a; z2.lp += (x2 - z2.lp) * a; x1 -= z1.lp; x2 -= z2.lp; }
          xb[i] = xp[i] = x1 * comp; R[i] = (x1 * cw + x2 * sw) * comp;
        }
        done.add('noise');
        if (!N.srcOnly) {
          const gb = N.trig === 'hitrun' ? this.hrB : this.envB, lv = N.level * vg, lp = v.lv.noise ?? lv; v.lv.noise = lv; const SL = this.sL.noise, SR = this.sR.noise; srcs.push('noise');
          for (let i = 0; i < n; i++) { const e = gb[i] * (lp + (lv - lp) * (i + 1) / n); SL[i] += xb[i] * e; SR[i] += R[i] * e; }
        }
      }
      v.sndU.length = 0;
      for (const src of this.crossOrder(VP)) {
        const c = VP[src]; if (!c.on) continue;
        let pos = this.pos[src], jmp = this.jmp[src];
        if (c.ph.mode === 'run') { pos = this.gpos[src]; jmp = this.gjmp[src]; }
        else this.phaseFor(src, v.ph[src], n, pos, jmp, c.ph.mode === 'trigger' || v.released, VP, v.vals);
        const freq = baseHz * Math.pow(2, this.oscSemis(VP, src, v.pitch) / 12);
        const osc = v[src], M = this.uniPlan(VP, src, v, freq), xpost = this.crossPrep(VP, src, v, freq, baseHz, done);
        if (M > 1 && c.uni && c.uni.style && c.uni.style !== 'unison' && !c.srcOnly) { for (let u = 1; u < M; u++) if (this.uGn[u] > 0.05 && Math.abs(this.uSt[u]) > 0.3) v.sndU.push(this.uSt[u]); }
        if (M > 1) {   // unison: render every voice, pan it, then run the shapers in stereo
          const tl = this.uL, tr = this.uR, prev = v.ugp[src], pan0 = c.pan || 0; tl.fill(0, 0, n); tr.fill(0, 0, n);
          let hi = 0; for (let u = 1; u < M; u++) if (Math.abs(this.uSt[u]) <= 1.01 && this.uSt[u] > hi) hi = this.uSt[u];
          for (let u = 0; u < M; u++) {
            const g1 = this.uGn[u], g0 = prev[u] < 0 ? g1 : prev[u]; prev[u] = g1; if (u > 0 && g0 <= 0 && g1 <= 0) continue;
            const t = u === 0 ? osc : v.uniTab(src, u), fu = Math.min(freq * Math.pow(2, this.uSt[u] / 12), ZSR * 0.45), near = u > 0 && Math.abs(this.uSt[u]) <= 1.01;
            // voices within a semitone of the root read the root's table (one build instead of eight); the root band-limits for the highest of them
            if (u === 0) t.render(this, c, pos, jmp, n, fu, this.tmp, false, Math.min(freq * Math.pow(2, hi / 12), ZSR * 0.45));
            else t.render(this, c, pos, jmp, n, fu, this.tmp, true, 0, near ? osc : null);
            if (u === 0 && VP.guard.basslock) this.fundGuard(osc, this.tmp, n, freq);
            const pa = Math.max(-1, Math.min(1, this.uPan[u] + pan0)), pl = Math.cos((pa + 1) * Math.PI / 4), pr = Math.sin((pa + 1) * Math.PI / 4);
            for (let i = 0; i < n; i++) { const x = this.tmp[i] * (g0 + (g1 - g0) * (i + 1) / n); tl[i] += x * pl; tr[i] += x * pr; }
          }
          for (let u = M; u < 8; u++) prev[u] = 0;
          v.shp[src].run(tl, n, c.warp, c.warpAmt || 0); v.shpR[src].run(tr, n, c.warp, c.warpAmt || 0); v.shp2[src].run(tl, n, c.warp2, c.warpAmt2 || 0); v.shp2R[src].run(tr, n, c.warp2, c.warpAmt2 || 0);
          this.xFM = this.xSync = this.xSpec = null;
          if (xpost) this.crossPost(xpost, v, src, osc, tl, tr, n);
          { const xb = this.xb[src], xp = v.xprev[src]; for (let i = 0; i < n; i++) { xb[i] = xp[i] = (tl[i] + tr[i]) * 0.7071; } done.add(src); }
          if (c.srcOnly) continue;   // source only: feeds the cross lanes, not the mix
          const gb = c.trig === 'hitrun' ? this.hrB : this.envB, lv = c.level * vg, lp = v.lv[src] ?? lv; v.lv[src] = lv;
          const SL = this.sL[src], SR = this.sR[src]; srcs.push(src);
          for (let i = 0; i < n; i++) { const e = gb[i] * (lp + (lv - lp) * (i + 1) / n); SL[i] += tl[i] * e; SR[i] += tr[i] * e; }
          continue;
        }
        v.ugp[src].fill(-1);
        osc.render(this, c, pos, jmp, n, Math.min(freq, ZSR * 0.45), this.tmp); v.shp[src].run(this.tmp, n, c.warp, c.warpAmt || 0); v.shp2[src].run(this.tmp, n, c.warp2, c.warpAmt2 || 0);
        this.xFM = this.xSync = this.xSpec = null;
        if (xpost) this.crossPost(xpost, v, src, osc, this.tmp, null, n);
        { const xb = this.xb[src], xp = v.xprev[src], tm = this.tmp; for (let i = 0; i < n; i++) xb[i] = xp[i] = tm[i]; done.add(src); }
        if (VP.guard.basslock) { const r = this.fundGuard(osc, this.tmp, n, freq); if (r && src === 'osc1' && (this.bassRd.note < 0 || v.target < this.bassRd.note)) { this.bassRd.note = v.target; this.bassRd.db = 20 * Math.log10((r.m1 + 1e-6) / (r.ref + 1e-6)); this.bassRd.add = r.add > 1e-5 ? 20 * Math.log10((r.m1 + r.add) / (r.m1 + 1e-6)) : 0; } }
        else osc.fg[6] = 0;
        if (c.srcOnly) continue;   // source only: feeds the cross lanes, not the mix
        const gb = c.trig === 'hitrun' ? this.hrB : this.envB, lv = c.level * vg;
        const pan = c.pan || 0, gl = Math.cos((pan + 1) * Math.PI / 4), gr = Math.sin((pan + 1) * Math.PI / 4);
        const lp = v.lv[src] ?? lv; v.lv[src] = lv;   // ramp modulated gain across the block (no zipper)
        const SL = this.sL[src], SR = this.sR[src]; srcs.push(src);
        for (let i = 0; i < n; i++) { const x = this.tmp[i] * gb[i] * (lp + (lv - lp) * (i + 1) / n); SL[i] += x * gl; SR[i] += x * gr; }
      }
      // per-voice pure sample (Trigger / Hit&Run playheads)
      const pc = VP.pure; v.pureOn = pc.on && pc.ph.mode !== 'run';
      if (v.pureOn) {
        const s = this.samples[pc.sample];
        if (s) {
          const pos = this.pos.pure, jmp = this.jmp.pure, st = v.ph.pure;
          this.phaseFor('pure', st, n, pos, jmp, pc.ph.mode === 'trigger' || v.released, VP, v.vals);
          const gb = pc.trig === 'hitrun' ? this.hrB : this.envB, lv = pc.level * vg;
          const pan = pc.pan || 0, gl = Math.cos((pan + 1) * Math.PI / 4), gr = Math.sin((pan + 1) * Math.PI / 4);
          const tgt = v.pureKill || (pc.ph.once && st.done) ? 0 : 1, lp = v.lv.pure ?? lv; v.lv.pure = lv; const SL = this.sL.pure, SR = this.sR.pure; srcs.push('pure');
          v.pPos = pos[n - 1]; const xpp = v.xprev.pure, pops0 = this.pureOps(VP);
          this.pureCross(VP, v, done, n, this.pxSpec, this.pxPost);
          let pops = pops0; if (this.pxSpec.length) { pops = this.pxOps; pops.length = 0; for (const o of pops0) pops.push(o); for (const o of this.pxSpec) pops.push(o); }
          v.glide.setOps(pops.length ? pops : ZNOOPS, pops.length ? { fN: baseHz, bpm: VP.bpm || 120, scale: VP.scale, samples: this.samples } : null);
          const PL = this.pL, PR = this.pR, post = this.pxPost.length > 0, cw = this.pWr;
          for (let i = 0; i < n; i++) {
            const ps = pos[i] * (s.len - 1);
            let l, r;
            if (pc.mode === 'tape') { v.raw.read(s, ps, jmp[i]); l = v.raw.l; r = v.raw.r; if (v.raw.aa) this.led.alias = 1; if (jmp[i]) this.led.smooth = 1; }
            else { v.glide.tick(this, s, ps, jmp[i]); l = v.glide.l; r = v.glide.r; }
            xpp[i] = (l + r) * 0.5; PL[i] = l; PR[i] = r;
            if (post) { const m = xpp[i]; v.pzl += (m - v.pzl) * 0.06; cw[i] = v.pzz <= 0 && v.pzl > 0 ? 1 : -1; v.pzz = v.pzl; }
          }
          if (post) this.pureXPost(v, this.pxPost, PL, PR, n, cw);
          if (!pc.srcOnly) for (let i = 0; i < n; i++) {
            v.pureGain += (tgt - v.pureGain) * 0.002;
            const g = gb[i] * (lp + (lv - lp) * (i + 1) / n) * v.pureGain;
            SL[i] += PL[i] * g * gl; SR[i] += PR[i] * g * gr;
          } else for (let i = 0; i < n; i++) v.pureGain += (tgt - v.pureGain) * 0.002;
        }
      }
      const f0 = baseHz * Math.pow(2, this.oscSemis(VP, 'osc1', v.pitch) / 12);
      this.meterSrcs(srcs, n);
      this.voiceOut(VP, v.dist, v.fs, n, f0, v.pitch, v.vel, srcs);
    }
    // global pure sample (Run playhead): keeps moving, notes only open the gate
    const pc = P.pure;
    if (pc.on && pc.ph.mode === 'run') {
      const s = this.samples[pc.sample];
      if (s) {
        const pos = this.gpos.pure, jmp = this.gjmp.pure, tg = pc.trig === 'hitrun' ? hrGate : gate;
        const lv = pc.level, pan = pc.pan || 0, gl = Math.cos((pan + 1) * Math.PI / 4), gr = Math.sin((pan + 1) * Math.PI / 4);
        const SL = this.sL.pure, SR = this.sR.pure; SL.fill(0); SR.fill(0);
        { const pops = this.pureOps(P); this.gGlide.setOps(pops.length ? pops.slice() : ZNOOPS, pops.length ? { fN: this.lastF0 || 110, bpm: P.bpm || 120, scale: P.scale, samples: this.samples } : null); }
        for (let i = 0; i < n; i++) {
          const ps = pos[i] * (s.len - 1); let l, r;
          if (pc.mode === 'tape') { this.gRaw.read(s, ps, jmp[i]); l = this.gRaw.l; r = this.gRaw.r; if (this.gRaw.aa) this.led.alias = 1; if (jmp[i]) this.led.smooth = 1; }
          else { this.gGlide.tick(this, s, ps, jmp[i]); l = this.gGlide.l; r = this.gGlide.r; }
          this.gpPrev[i] = (l + r) * 0.5;
          this.gGate += (tg - this.gGate) * 0.003;
          if (!pc.srcOnly) { SL[i] += l * this.gGate * lv * gl; SR[i] += r * this.gGate * lv * gr; }
        }
        this.meterSrcs(['pure'], n);
        this.voiceOut(P, this.gdist, this.gfs, n, this.lastF0, this.lastNote, 0.8, ['pure']);
      }
    }
    const PF = this.fxVoice && newestV && newestV.active ? zApplyMods(P0, this.modGroups, Object.assign({}, gv, newestV.vals)) : P;
    if (PF.xblend && PF.xblend.on && (PF.xblend.glue || 0) > 0.001) { const gg = 1 + P.xblend.glue * 6, nn = Math.tanh(gg); for (let i = 0; i < n; i++) { mixL[i] = Math.tanh(mixL[i] * gg) / nn * (1 / (1 + P.xblend.glue * 0.5)) + mixL[i] * 0; mixR[i] = Math.tanh(mixR[i] * gg) / nn * (1 / (1 + P.xblend.glue * 0.5)); } }
    if (PF.xdly && PF.xdly.on) this.dly.process(PF.xdly, mixL, mixR, n, P.bpm || 120);
    if (PF.xrev && PF.xrev.on) this.rev.process(PF.xrev, mixL, mixR, n);
    if (PF.xflg && PF.xflg.on) this.flg.process(PF.xflg, mixL, mixR, n);
    this.comp.process(mixL, mixR, n, PF.comp);
    if (PF.meq && PF.meq.on) this.meq.process(PF.meq, mixL, mixR, n);
    // output stage: mono-safe lows, DC block, master, limiter
    const mg = PF.master ?? 0.8, kLow = 1 - Math.exp(-TWO_PI * 120 / ZSR), rel = Math.exp(-1 / (0.08 * ZSR));
    const dOut = 1 / (0.004 * ZSR), dIn = 1 / (0.006 * ZSR);
    let peakGR = 1, outPk = 0;
    for (let i = 0; i < n; i++) {
      let l = mixL[i], r = mixR[i];
      if (P.guard.monobass) {
        this.lowL[0] += (l - this.lowL[0]) * kLow; this.lowL[1] += (this.lowL[0] - this.lowL[1]) * kLow;
        this.lowR[0] += (r - this.lowR[0]) * kLow; this.lowR[1] += (this.lowR[0] - this.lowR[1]) * kLow;
        const m = 0.5 * (this.lowL[1] + this.lowR[1]); l = l - this.lowL[1] + m; r = r - this.lowR[1] + m;
      }
      const yl = l - this.dcxL + 0.9995 * this.dcL; this.dcxL = l; this.dcL = yl;
      const yr = r - this.dcxR + 0.9995 * this.dcR; this.dcxR = r; this.dcR = yr;
      l = yl * mg; r = yr * mg;
      // switch declick
      if (this.duckDir === -1) { this.duck -= dOut; if (this.duck <= 0) { this.duck = 0; this.duckDir = 1; } }
      else if (this.duckDir === 1 && !this.pending) { this.duck += dIn; if (this.duck >= 1) { this.duck = 1; this.duckDir = 0; } }
      if (this.duck < 1) { const dg = this.duck * this.duck * (3 - 2 * this.duck); l *= dg; r *= dg; }
      if (P.guard.limiter) {
        // look-ahead limiter: sees peaks 1.5 ms early and ramps the gain down in time, so loud attacks get turned down
        // instead of squared off; a soft knee above 0.9 only catches what slips through
        const pk = Math.max(Math.abs(l), Math.abs(r)), thr = 0.89, want = pk > thr ? thr / pk : 1;
        if (want < this.gEnd || (want < this.gCur && this.gStep >= 0)) { this.gEnd = Math.min(this.gEnd, want); const st = (this.gEnd - this.gCur) / ZLA; if (st < this.gStep || this.gStep >= 0) this.gStep = st; }
        if (this.gStep < 0) { this.gCur += this.gStep; if (this.gCur <= this.gEnd) { this.gCur = this.gEnd; this.gStep = 0; this.gHold = ZLHOLD; } }
        else if (this.gHold > 0) this.gHold--;
        else { this.gCur = 1 + (this.gCur - 1) * rel; this.gEnd = Math.max(this.gEnd, this.gCur); }
        const w = this.laW, dl = this.laL[w], dr = this.laR[w]; this.laL[w] = l; this.laR[w] = r; this.laW = (w + 1) % ZLA;
        l = zKnee(dl * this.gCur); r = zKnee(dr * this.gCur); if (this.gCur < peakGR) peakGR = this.gCur;
      }
      OL[i] = Number.isFinite(l) ? l : 0; OR[i] = Number.isFinite(r) ? r : 0;
      const ao = Math.abs(OL[i]) + Math.abs(OR[i]); if (ao > outPk) outPk = ao;
    }
    if (peakGR < 0.89) this.led.level = 1;
    if (outPk > this.mtr.out) this.mtr.out = outPk;
    // status for the UI ~30 Hz
    if (++this.statusCount >= Math.round(ZSR / 128 / 30)) {
      this.statusCount = 0;
      const posOut = {};
      for (const src of ZSRC) {
        const c = P[src];
        if (c.ph.mode === 'run') posOut[src] = [this.gpos[src][n - 1]];
        else posOut[src] = this.voices.filter(v => v.active).map(v => v.ph[src].sm);
      }
      if (this.busyBlocks >= 200) { this.load = this.busy / (this.busyBlocks * n / ZSR * 1000); this.busy = 0; this.busyBlocks = 0; }
      const phx = {}, actv = this.voices.filter(v => v.active);
      for (const src of ZSRC) { const p = P[src].ph, f = st => (p.once && st.done) ? 0.999 : zFrac(st.tot + p.offset); phx[src] = p.mode === 'run' ? [f(this.g[src])] : actv.map(v => f(v.ph[src])); }
      const envMon = actv.map(v => [v.env.monX(P.env), v.env.v, v.env.st === 6 ? 1 : 0]);
      const newest = actv.reduce((a, b) => (!a || b.age > a.age) ? b : a, null);
      const live = Object.assign({}, this.gvals, newest ? newest.vals : {});
      const lfoPh = {}, menv = {};
      for (const sl of ZMSLOT) {
        const kind = zSlotKind(P0, sl), O = zSlotObj(P0, sl, kind); if (!O) continue; const isL = sl[0] === 'l';
        if (kind === 'env') { menv[sl] = actv.map(v => { const E = isL ? v.menvL[+sl[3]] : sl === 'env2' ? v.menv2 : v.menv3; return [E.monX(O), E.v, E.st === 6 ? 1 : 0]; }); continue; }
        const len = Math.max(1, Math.min((O.steps || []).length || 1, (O.len | 0) || (O.steps || []).length || 1));
        const f = st => kind === 'lfo' ? ((O.once && st.done) ? 0.999 : zFrac(st.tot + (O.offset || 0))) : ((st.tot % len) + len) % len / len;
        lfoPh[sl] = O.mode === 'run' ? [f(isL ? this.glfo[+sl[3]] : this.glfoE[sl])] : actv.map(v => f(isL ? v.lfo[+sl[3]] : v.lfoE[sl]));
      }
      // sounding pitches for the keyboard glow: [pitch incl. glide + bend, loudness, …unison/chord intervals]
      const pbr0 = P0.pbRange ?? 2, snd = actv.map(v => [zTune(P0.tuning, v.pitch) + this.pbS * pbr0, v.env.v].concat(v.sndU.map(u => zTune(P0.tuning, v.pitch + u) + this.pbS * pbr0)));
      const cm = this.comp; this.port.postMessage({ type: 'status', comp: [0, 1, 2].map(b => [cm.mIn[b], cm.mOut[b], cm.mGr[b]]), pos: posOut, phx, env: envMon, live, lfoPh, menv, snd, led: this.led, gr: peakGR, voices: actv.length, load: this.load, meter: Object.assign({}, this.mtr), bass: Object.assign({}, this.bassRd) }); this.bassRd.note = -1;
      this.led = { smooth: 0, alias: 0, trans: 0, level: 0, voices: 0 }; { const M = this.mtr; M.osc1 = 0; M.osc2 = 0; M.pure = 0; M.sub = 0; M.out = 0; }
    }
    return true;
  }
}
if (typeof registerProcessor === 'function') registerProcessor('zorp', ZorpProcessor);
