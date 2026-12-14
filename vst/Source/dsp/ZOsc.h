// Table oscillator (ZTable): shape-line tables built by inverse FFT, cubic reads, phase warps, cross FM / sync hooks.
#pragma once
#include "ZSample.h"

namespace zc {

inline uint64_t fnv(uint64_t h, double x) { uint64_t b; std::memcpy(&b, &x, 8); for (int i = 0; i < 8; i++) { h ^= (b >> (i * 8)) & 0xff; h *= 1099511628211ULL; } return h; }
inline uint64_t fnvs(uint64_t h, const std::string& s) { for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; } return h; }

struct XSpecOp { int t; double a, b; XSrc S; };
struct OscCtx {   // what the processor lends an oscillator while it renders (proc.* in engine.js)
    double sr = 44100; bool eco = false;
    const CardBank* bank = nullptr; const std::map<std::string, Card>* user = nullptr; const FFT* fft = nullptr;
    float* tre = nullptr; float* tim = nullptr; float* cr = nullptr; float* ci = nullptr;
    // cross synthesis for the osc being rendered
    const XSpecOp* xspec = nullptr; int nxspec = 0; uint64_t xkey = 0;
    const float* fmBuf = nullptr; double fmD = 0, fmRes = 0;
    const float* syW = nullptr; int sySoft = 2; double syWin = 0;
    const std::vector<float>* win = nullptr; Led* led = nullptr; float* nre = nullptr; float* nim = nullptr;
};

class ZTable {
public:
    std::vector<float> tA, tB; float* cur; float* prev;
    double xf = 1, xfStep = 1.0 / 128, phase = 0, ph0 = 0, incB = 0, xf0 = 1; uint64_t key = 0; bool hasKey = false; int seed = 0;
    double fg[8] = {};
    float hcr[KMAX + 2] = {}, hci[KMAX + 2] = {}; int hK = 0; double hf = 0;
    float wr[1024]; int sxN = 0, sxT = 1; double sxPh = 0;
    // sample mode: harmonic resynthesis of the sample + its noise layer + transient grains
    std::vector<float> nola, nout; int nidx = H; ZRand rnd; ZGrains grains; double lastS = 0; bool hasLastS = false; double lastBuildS = -1e9; int64_t blk = 0;
    explicit ZTable(int seed_ = 1) : tA(TBL + 4, 0.f), tB(TBL + 4, 0.f), seed(seed_), nola(N, 0.f), nout(H, 0.f), rnd(seed_ * 97 + 5) { cur = tA.data(); prev = tB.data(); phase = zHash(seed * 13 + 1); }
    ZTable(const ZTable&) = delete;
    void fresh() { reset(); phase = zHash(seed * 13 + 1); xfStep = 1.0 / 128; hK = 0; hf = 0; sxN = 0; sxT = 1; sxPh = 0; ph0 = 0; incB = 0; xf0 = 1; std::fill(std::begin(wr), std::end(wr), 0.f); cur = tA.data(); prev = tB.data(); rnd = ZRand(seed * 97 + 5); }   // a new ZTable
    void reset() { blk = 0; lastBuildS = -1e9; std::fill(nola.begin(), nola.end(), 0.f); nidx = H - ((seed * 37) & 127); grains.reset(); hasLastS = false; hasKey = false; xf = 1; std::fill(tA.begin(), tA.end(), 0.f); std::fill(tB.begin(), tB.end(), 0.f); std::fill(std::begin(fg), std::end(fg), 0.0); }
    void writeTable(const OscCtx& c, float* re, float* im) {
        c.fft->transform(re, im, true);
        float* t = cur; t[0] = re[TBL - 1]; for (int n = 0; n < TBL; n++) t[n + 1] = re[n]; t[TBL + 1] = re[0]; t[TBL + 2] = re[1]; t[TBL + 3] = re[2];
    }
    void swap(int steps) { std::swap(prev, cur); xf = 0; xfStep = 1.0 / steps; }
    void buildShape(const OscCtx& c, double pos, int K, const Osc& cfg, const Line& line, double freq) {
        float* re = c.tre; float* im = c.tim; float* cr = c.cr; float* ci = c.ci;
        zShapeCoefs(*c.bank, c.user, pos, K, cr, ci, line); std::fill(re, re + TBL, 0.f); std::fill(im, im + TBL, 0.f);
        if (isSpecW(cfg.warp)) zSpecWarp(cfg.warp, cfg.warpAmt, cr, ci, K);
        if (isSpecW(cfg.warp2)) zSpecWarp(cfg.warp2, cfg.warpAmt2, cr, ci, K);
        for (int k = 1; k <= K; k++) { hcr[k] = cr[k]; hci[k] = ci[k]; } hK = K; hf = freq;
        for (int i = 0; i < c.nxspec; i++) zCrossSpec(c.xspec[i].t, c.xspec[i].a, c.xspec[i].b, cr, ci, K, freq, c.xspec[i].S);
        double pw = 0; for (int k = 1; k <= K; k++) pw += (double(cr[k]) * cr[k] + double(ci[k]) * ci[k]) * 0.5;
        const double g = 0.3 / std::sqrt(pw + 1e-12) * TBL / 2;   // guardrail: equal loudness across shapes
        for (int k = 1; k <= K; k++) { re[k] = float(double(cr[k]) * g); im[k] = float(double(ci[k]) * g); re[TBL - k] = re[k]; im[TBL - k] = -im[k]; }
        writeTable(c, re, im);
    }
    void buildSample(const OscCtx& c, const Sample& sm, double posS, double freq, const Osc& cfg, int K) {
        float* re = c.tre; float* im = c.tim; std::fill(re, re + TBL, 0.f); std::fill(im, im + TBL, 0.f);
        double pe = zRemap(sm, posS) / H; pe = std::min(sm.F - 1.001, std::max(0.0, pe));
        const int f0i = int(std::floor(pe)); const double a = pe - f0i; const size_t o0 = size_t(f0i) * B, o1 = o0 + B; const float* env = sm.envT.data();
        const double f0e = sm.f0[size_t(f0i)] + (sm.f0[size_t(f0i + 1)] - sm.f0[size_t(f0i)]) * a;
        const double ff = std::pow(2, cfg.formant / 12), binHz = sm.sr / N, base = cfg.preserve ? freq : f0e;
        const double comp = cfg.preserve ? std::sqrt(std::min(4.0, std::max(0.25, freq / f0e))) : 1, g = comp * cfg.tone * TBL / 2; const Phases& PH = ZPH();
        for (int k = 1; k <= K; k++) {
            const double b = k * base / ff / binHz; if (b >= B - 2) break;
            const int bi = int(std::floor(b)); const double bt = b - bi;
            const double e0 = env[o0 + size_t(bi)] + (env[o0 + size_t(bi) + 1] - env[o0 + size_t(bi)]) * bt, e1 = env[o1 + size_t(bi)] + (env[o1 + size_t(bi) + 1] - env[o1 + size_t(bi)]) * bt;
            const double amp = (e0 + (e1 - e0) * a) * g;
            re[k] = float(amp * PH.c[k]); im[k] = float(amp * PH.s[k]); re[TBL - k] = re[k]; im[TBL - k] = -im[k];
        }
        const bool sw = isSpecW(cfg.warp) || isSpecW(cfg.warp2);
        if (isSpecW(cfg.warp)) zSpecWarp(cfg.warp, cfg.warpAmt, re, im, K);
        if (isSpecW(cfg.warp2)) zSpecWarp(cfg.warp2, cfg.warpAmt2, re, im, K);
        for (int k = 1; k <= K; k++) { hcr[k] = re[k]; hci[k] = im[k]; } hK = K; hf = freq;
        for (int i = 0; i < c.nxspec; i++) zCrossSpec(c.xspec[i].t, c.xspec[i].a, c.xspec[i].b, re, im, K, freq, c.xspec[i].S);
        if (sw || c.nxspec) for (int k = 1; k <= K; k++) { re[TBL - k] = re[k]; im[TBL - k] = -im[k]; }
        writeTable(c, re, im);
    }
    void noiseHop(const OscCtx& c, const Sample& sm, double posS, const Osc& cfg) {
        float* re = c.nre; float* im = c.nim; double bm[NB];
        double pe = zRemap(sm, posS) / H; pe = std::min(sm.F - 1.001, std::max(0.0, pe));
        const int f0i = int(std::floor(pe)); const double a = pe - f0i; const float* e = sm.envN.data(); const float* bp = sm.bandPos.data(); const double ff = std::pow(2, cfg.formant / 12), lvl = cfg.noise;
        double mx = 0;
        for (int b = 0; b < NB; b++) { const double m0 = e[size_t(f0i) * NB + size_t(b)], m1 = e[size_t(f0i + 1) * NB + size_t(b)]; bm[b] = float((m0 + (m1 - m0) * a) * lvl); if (bm[b] > mx) mx = bm[b]; }
        if (mx < 2e-5 * N) { std::copy(nola.begin(), nola.begin() + H, nout.begin()); std::copy(nola.begin() + H, nola.end(), nola.begin()); std::fill(nola.end() - H, nola.end(), 0.f); return; }
        std::fill(re, re + N, 0.f); std::fill(im, im + N, 0.f);
        const double inv = 1 / ff; const float* Z = ZT();
        for (int k = 1; k < B - 1; k++) {
            const int src = int(std::round(k * inv)); if (src >= B) break;
            const double bf = bp[src]; const int bi = std::min(NB - 2, int(bf)); const double bt = bf - bi;
            const double m = bm[bi] + (bm[bi + 1] - bm[bi]) * bt; const int j = int(rnd.next() * 4096);
            re[k] = float(m * Z[(j + 1024) & 4095]); im[k] = float(m * Z[j]); re[N - k] = re[k]; im[N - k] = -im[k];
        }
        c.fft->transform(re, im, true);
        const double sc = 1 / 1.5; const auto& w = *c.win;
        for (int n = 0; n < N; n++) nola[size_t(n)] = float(nola[size_t(n)] + re[n] * w[size_t(n)] * sc);
        std::copy(nola.begin(), nola.begin() + H, nout.begin()); std::copy(nola.begin() + H, nola.end(), nola.begin()); std::fill(nola.end() - H, nola.end(), 0.f);
    }
    static double cub(const float* t, int j, double f) {
        const double xm = t[j], x0 = t[j + 1], x1 = t[j + 2], x2 = t[j + 3];
        const double c1 = 0.5 * (x1 - xm), c2 = xm - 2.5 * x0 + 2 * x1 - 0.5 * x2, c3 = 0.5 * (x2 - xm) + 1.5 * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }
    // shape-mode render (sample mode lives in the sampler port). share: read another table (unison voices near the root)
    void render(const OscCtx& c, const Osc& cfg, const Line& line, uint64_t lineHash, const double* pos, const uint8_t* jmp, int n, double freq, float* out, double kFreq, ZTable* share, const Sample* sm, bool tonal) {
        struct WL { int t; double a, e, r, m; } W[2]; int nw = 0;
        const int wt[2] = {cfg.warp, cfg.warp2}; const double wa[2] = {cfg.warpAmt, cfg.warpAmt2};
        for (int l = 0; l < 2; l++) { const double a = wa[l]; if (isPhaseW(wt[l]) && a > 0.0005) W[nw++] = {wt[l], a, std::exp(a * 2.5), 1 + a * 7, 0.5 - a * 0.45}; }
        double fac = 1; for (int l = 0; l < nw; l++) fac *= W[l].t == W_BEND ? W[l].e : W[l].t == W_SYNC ? W[l].r : W[l].t == W_SQUEEZE ? 0.5 / W[l].m : 2;
        const bool FM = c.fmBuf != nullptr;
        const int K = std::max(1, std::min(c.eco ? 160 : KMAX, int(std::floor((0.45 * c.sr - (FM ? c.fmRes : 0)) / ((kFreq > 0 ? kFreq : freq) * fac)))));
        const Sample* S = nullptr;
        if (share) {}
        else if (cfg.mode == 1) {
            S = sm; if (!S) { std::fill(out, out + n, 0.f); return; }
            const double posS = pos[0] * (S->len - 1);
            uint64_t k = 1469598103934665603ULL; k = fnv(k, K); k = fnv(k, cfg.formant); k = fnv(k, cfg.preserve); k = fnv(k, cfg.tone); k = fnv(k, std::round(freq * 100)); k = fnv(k, cfg.sample);
            if (isSpecW(cfg.warp)) { k = fnv(k, cfg.warp); k = fnv(k, std::round(cfg.warpAmt * 300)); }
            if (isSpecW(cfg.warp2)) { k = fnv(k, 100 + cfg.warp2); k = fnv(k, std::round(cfg.warpAmt2 * 300)); }
            k ^= c.xkey; k *= 1099511628211ULL;
            const bool moved = std::abs(posS - lastBuildS) > 0.5;
            if (!hasKey || key != k || (moved && ((blk + seed) & 3) == 0)) { const bool first = !hasKey; swap(first ? 1 : 512); buildSample(c, *S, posS, freq, cfg, K); key = k; hasKey = true; lastBuildS = posS; if (first) xf = 1; }
            blk++;
            const double endS = pos[n - 1] * (S->len - 1);
            if (!hasLastS) { lastS = posS - 1; hasLastS = true; }
            bool jumped = false; for (int i = 0; i < n; i++) if (jmp[i]) { jumped = true; break; }
            if (!tonal && cfg.trans > 0 && !jumped && endS > lastS) grains.fire(*S, lastS, endS, 0, cfg.trans, c.led, c.sr);
            lastS = endS;
        } else {
            const double p = pos[0];
            uint64_t k = 1469598103934665603ULL; k = fnv(k, std::round(p * 2000)); k = fnv(k, K); k ^= lineHash; k *= 1099511628211ULL;
            if (isSpecW(cfg.warp)) { k = fnv(k, cfg.warp); k = fnv(k, std::round(cfg.warpAmt * 300)); }
            if (isSpecW(cfg.warp2)) { k = fnv(k, 100 + cfg.warp2); k = fnv(k, std::round(cfg.warpAmt2 * 300)); }
            k ^= c.xkey; k *= 1099511628211ULL;
            if (!hasKey || key != k) { const bool first = !hasKey; swap(first ? 1 : 128); buildShape(c, p, K, cfg, line, freq); key = k; hasKey = true; if (first) xf = 1; }
        }
        const bool useNoise = S && !tonal && cfg.noise > 0, useGr = S && !tonal;
        const float* A = share ? share->cur : cur; const float* Bt = share ? share->prev : prev; const double inc = freq / c.sr;
        double x = share ? share->xf0 : xf; const double xfS = share ? share->xfStep : xfStep; xf0 = x;
        ph0 = phase; incB = inc;
        for (int i = 0; i < n; i++) {
            wr[i] = -1;
            if (c.syW && c.syW[i] >= 0 && phase >= c.syWin) { sxPh = phase; sxT = sxN = c.sySoft; phase = std::min(0.999, c.syW[i] * inc); }
            double ph = phase, g = 1, ph2 = -1, wm = 0;
            if (FM) { ph += c.fmD * c.fmBuf[i]; ph -= std::floor(ph); }
            for (int l = 0; l < nw; l++) {
                const WL& L = W[l];
                if (L.t == W_BEND) { ph = std::pow(ph, L.e); if (ph2 >= 0) ph2 = std::pow(ph2, L.e); }
                else if (L.t == W_SYNC) { double q = ph * L.r; ph = q - std::floor(q); if (ph2 >= 0) { q = ph2 * L.r; ph2 = q - std::floor(q); } if (phase > 0.97) g = (1 - phase) / 0.03; }
                else if (L.t == W_SQUEEZE) { const double m = L.m; ph = ph < m ? 0.5 * ph / m : 0.5 + 0.5 * (ph - m) / (1 - m); if (ph2 >= 0) ph2 = ph2 < m ? 0.5 * ph2 / m : 0.5 + 0.5 * (ph2 - m) / (1 - m); }
                else if (ph2 < 0) { ph2 = ph < 0.5 ? 2 * ph : 2 - 2 * ph; wm = L.a; }
                else wm = std::max(wm, L.a);
            }
            const double xx = std::min(TBL - 1e-6, ph * TBL); const int j = int(xx); const double t = xx - j;
            const double ca = cub(A, j, t), cb = x < 1 ? cub(Bt, j, t) : 0;
            double v = cb + (ca - cb) * x;
            if (ph2 >= 0) { const double x2 = std::min(TBL - 1e-6, ph2 * TBL); const int j2 = int(x2); const double t2 = x2 - j2; const double m2 = cub(A, j2, t2), n2 = x < 1 ? cub(Bt, j2, t2) : 0; v = v * (1 - wm) + (n2 + (m2 - n2) * x) * wm; }
            v *= g;
            if (sxN > 0) { const double xo = std::min(TBL - 1e-6, sxPh * TBL); const int jo = int(xo); const double w = double(sxN) / sxT; v = v * (1 - w) + cub(A, jo, xo - jo) * w; sxPh += inc; if (sxPh >= 1) sxPh -= 1; sxN--; }
            if (x < 1) { x += xfS; if (x > 1) x = 1; }
            phase += inc; if (phase >= 1) { phase -= 1; wr[i] = float(phase / inc); }
            if (useNoise) { if (nidx >= H) { noiseHop(c, *S, pos[i] * (S->len - 1), cfg); nidx = 0; } v += nout[size_t(nidx++)]; }
            if (useGr) { grains.tick(*S, c.sr); v += 0.5 * (grains.l + grains.r); }
            out[i] = float(v);
        }
        if (!share) xf = x;
    }
};

} // namespace zc
