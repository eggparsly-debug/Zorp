// Table oscillator (ZTable): shape-line tables built by inverse FFT, cubic reads, phase warps, cross FM / sync hooks.
#pragma once
#include "ZParams.h"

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
};

class ZTable {
public:
    std::vector<float> tA, tB; float* cur; float* prev;
    double xf = 1, xfStep = 1.0 / 128, phase = 0, ph0 = 0, incB = 0, xf0 = 1; uint64_t key = 0; bool hasKey = false; int seed = 0;
    double fg[8] = {};
    float hcr[KMAX + 2] = {}, hci[KMAX + 2] = {}; int hK = 0; double hf = 0;
    float wr[1024]; int sxN = 0, sxT = 1; double sxPh = 0;
    explicit ZTable(int seed_ = 1) : tA(TBL + 4, 0.f), tB(TBL + 4, 0.f), seed(seed_) { cur = tA.data(); prev = tB.data(); phase = zHash(seed * 13 + 1); }
    ZTable(const ZTable&) = delete;
    void fresh() { reset(); phase = zHash(seed * 13 + 1); xfStep = 1.0 / 128; hK = 0; hf = 0; sxN = 0; sxT = 1; sxPh = 0; ph0 = 0; incB = 0; xf0 = 1; std::fill(std::begin(wr), std::end(wr), 0.f); cur = tA.data(); prev = tB.data(); }   // a new ZTable
    void reset() { hasKey = false; xf = 1; std::fill(tA.begin(), tA.end(), 0.f); std::fill(tB.begin(), tB.end(), 0.f); std::fill(std::begin(fg), std::end(fg), 0.0); }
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
    static double cub(const float* t, int j, double f) {
        const double xm = t[j], x0 = t[j + 1], x1 = t[j + 2], x2 = t[j + 3];
        const double c1 = 0.5 * (x1 - xm), c2 = xm - 2.5 * x0 + 2 * x1 - 0.5 * x2, c3 = 0.5 * (x2 - xm) + 1.5 * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }
    // shape-mode render (sample mode lives in the sampler port). share: read another table (unison voices near the root)
    void render(const OscCtx& c, const Osc& cfg, const Line& line, uint64_t lineHash, const double* pos, int n, double freq, float* out, double kFreq, ZTable* share) {
        struct WL { int t; double a, e, r, m; } W[2]; int nw = 0;
        const int wt[2] = {cfg.warp, cfg.warp2}; const double wa[2] = {cfg.warpAmt, cfg.warpAmt2};
        for (int l = 0; l < 2; l++) { const double a = wa[l]; if (isPhaseW(wt[l]) && a > 0.0005) W[nw++] = {wt[l], a, std::exp(a * 2.5), 1 + a * 7, 0.5 - a * 0.45}; }
        double fac = 1; for (int l = 0; l < nw; l++) fac *= W[l].t == W_BEND ? W[l].e : W[l].t == W_SYNC ? W[l].r : W[l].t == W_SQUEEZE ? 0.5 / W[l].m : 2;
        const bool FM = c.fmBuf != nullptr;
        const int K = std::max(1, std::min(c.eco ? 160 : KMAX, int(std::floor((0.45 * c.sr - (FM ? c.fmRes : 0)) / ((kFreq > 0 ? kFreq : freq) * fac)))));
        if (!share) {
            const double p = pos[0];
            uint64_t k = 1469598103934665603ULL; k = fnv(k, std::round(p * 2000)); k = fnv(k, K); k ^= lineHash; k *= 1099511628211ULL;
            if (isSpecW(cfg.warp)) { k = fnv(k, cfg.warp); k = fnv(k, std::round(cfg.warpAmt * 300)); }
            if (isSpecW(cfg.warp2)) { k = fnv(k, 100 + cfg.warp2); k = fnv(k, std::round(cfg.warpAmt2 * 300)); }
            k ^= c.xkey; k *= 1099511628211ULL;
            if (!hasKey || key != k) { const bool first = !hasKey; swap(first ? 1 : 128); buildShape(c, p, K, cfg, line, freq); key = k; hasKey = true; if (first) xf = 1; }
        }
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
            out[i] = float(v);
        }
        if (!share) xf = x;
    }
};

} // namespace zc
