// Filter slots (ZFilter): analog (SVF / ladder / diode / MS-20 with morph), harmonic (odd / even / nth / comb / tilt / spread),
// Klatt-cascade formant filter, the type-aware warp lane, partial level matching.
#pragma once
#include "ZParams.h"

namespace zc {

struct Vowel { double f[4], g[4]; };
inline void zVowel(double vf, double vo, Vowel& out) {
    static const double F[3][3][4] = {{{270, 2290, 3010, 3500}, {320, 1650, 2500, 3500}, {300, 870, 2240, 3200}}, {{400, 2000, 2600, 3400}, {500, 1500, 2500, 3500}, {450, 800, 2600, 3300}}, {{750, 1750, 2450, 3400}, {780, 1300, 2500, 3400}, {730, 1090, 2440, 3400}}};
    static const double A[3][3][4] = {{{0, -20, -25, -30}, {0, -14, -24, -30}, {0, -12, -30, -40}}, {{0, -15, -20, -28}, {0, -10, -20, -28}, {0, -9, -28, -36}}, {{0, -8, -20, -28}, {0, -6, -24, -30}, {0, -5, -28, -33}}};
    vf = clamp01(vf) * 2; vo = clamp01(vo) * 2;
    const int c = std::min(1, int(std::floor(vf))), r = std::min(1, int(std::floor(vo))); const double tx = vf - c, ty = vo - r;
    for (int i = 0; i < 4; i++) {
        auto lf = [&](int rr, int cc) { return std::log(F[rr][cc][i]); };
        out.f[i] = std::exp((lf(r, c) * (1 - tx) + lf(r, c + 1) * tx) * (1 - ty) + (lf(r + 1, c) * (1 - tx) + lf(r + 1, c + 1) * tx) * ty);
        const double a = (A[r][c][i] * (1 - tx) + A[r][c + 1][i] * tx) * (1 - ty) + (A[r + 1][c][i] * (1 - tx) + A[r + 1][c + 1][i] * tx) * ty;
        out.g[i] = std::pow(10, a / 20);
    }
}
// which warps each filter family offers
inline bool fwarpAllowed(int type, int w) {
    static const int AN[] = {FW_SPLIT, FW_RIPPLE, FW_TILT, FW_MIRROR, FW_FOLD, FW_ASYM, FW_RECT, FW_CRUSH, FW_GRIT, FW_FM, FW_PING, FW_FOLLOW, FW_DRIFT};
    static const int CO[] = {FW_STRETCH, FW_SPLIT, FW_FOLD, FW_ASYM, FW_RECT, FW_CRUSH, FW_GRIT, FW_FM, FW_PING, FW_FOLLOW, FW_DRIFT};
    static const int HA[] = {FW_STRETCH, FW_SPLIT, FW_FM, FW_DRIFT};
    static const int TI[] = {FW_FM, FW_FOLLOW, FW_DRIFT}; static const int SP[] = {FW_FOLLOW, FW_DRIFT};
    static const int FO[] = {FW_BREATH, FW_NASAL, FW_ROUND, FW_RHOTIC, FW_PHARYNG, FW_CREAK, FW_JITTER, FW_FOLLOW, FW_DRIFT};
    auto in = [&](const int* a, size_t n) { for (size_t i = 0; i < n; i++) if (a[i] == w) return true; return false; };
    if (w == FW_NONE) return false;
    if (type <= FT_MS20) return in(AN, std::size(AN));
    if (type == FT_COMB) return in(CO, std::size(CO));
    if (type == FT_ODD || type == FT_EVEN || type == FT_NTH) return in(HA, std::size(HA));
    if (type == FT_TILT) return in(TI, std::size(TI)); if (type == FT_SPREAD) return in(SP, std::size(SP));
    return in(FO, std::size(FO));
}
struct LoopFn {
    int t = 0; double a = 0, k = 0, gC = 1, q = 0, b = 0;
    bool set(int wt, double wa) {
        t = 0; a = wa;
        if (wt == FW_FOLD) { t = wt; k = 1 + a * 5; } else if (wt == FW_ASYM) { t = wt; gC = 1 + 0.15 * a; }
        else if (wt == FW_RECT) { t = wt; k = 1 - 1.5 * a; gC = 1 + 0.2 * a; } else if (wt == FW_CRUSH) { t = wt; q = std::pow(2, 7 - 4 * a); b = a * 0.75; }
        return t != 0;
    }
    double operator()(double x) const {
        switch (t) {
            case FW_FOLD: return (1 - a) * x + a * std::sin(x * k) / k;
            case FW_ASYM: return (x >= 0 ? x : x * (1 - 0.75 * a)) * gC;
            case FW_RECT: return (x >= 0 ? x : x * k) * gC;
            case FW_CRUSH: return (1 - b) * x + b * std::round(x * q) / q;
        }
        return x;
    }
};
inline double zFormantMod(int t, double a, double* f) {
    if (!a) return 1;
    if (t == FW_ROUND) { f[0] *= 1 - 0.06 * a; f[1] *= 1 - 0.28 * a; f[2] *= 1 - 0.14 * a; f[3] *= 1 - 0.07 * a; }
    else if (t == FW_RHOTIC) { const double tg = std::max(f[1] + 250, 1550.0); f[2] += (tg - f[2]) * a; f[1] = f[1] + (std::min(f[1], 1350.0) - f[1]) * a * 0.5; f[3] *= 1 - 0.12 * a; }
    else if (t == FW_PHARYNG) { f[0] = std::min(1100.0, f[0] * (1 + 0.38 * a)); f[1] *= 1 - 0.24 * a; }
    else if (t == FW_NASAL) { f[0] *= 1 + 0.12 * a; f[1] *= 1 - 0.05 * a; return 1 + 1.8 * a; }
    else if (t == FW_BREATH) return 1 + 1.2 * a;
    return 1;
}

class ZFilter {
public:
    static constexpr int RN = 4096;
    float s[32] = {}, s2[32] = {}, bq[16] = {}, ap[48] = {}, jit[8] = {};
    std::vector<float> ring; int w = 0;
    double ri = 1e-6, ro = 1e-6, g0 = -1, fol = 0, dr = 0, drT = 0, drN = 0, fmPh = 0, ck = 0, ckJ = 1, fOut = 0, lastMul = 1;
    int type = -1; int64_t age = 0; uint32_t rs = 12345;
    bool bl = false;   // bass lock (set by the engine)
    double sr = 44100;
    float tL[1024], tR[1024], sL[1024], sR[1024], mul[1024];
    ZFilter() : ring(size_t(RN) * 2, 0.f) {}
    void reset() { std::fill(std::begin(s), std::end(s), 0.f); std::fill(std::begin(s2), std::end(s2), 0.f); std::fill(std::begin(bq), std::end(bq), 0.f); std::fill(std::begin(ap), std::end(ap), 0.f); std::fill(ring.begin(), ring.end(), 0.f); ri = 1e-6; ro = 1e-6; g0 = -1; age = 0; fol = 0; dr = 0; fmPh = 0; std::fill(std::begin(jit), std::end(jit), 0.f); lastMul = 1; }
    double rnd() { rs = rs * 1664525u + 1013904223u; return rs / 4294967296.0; }
    void motion(int wt, double, double rin, int n) {
        if (wt == FW_FOLLOW) { const double e = std::min(1.0, std::sqrt(rin / (2 * n)) * 3.2); fol += (e - fol) * (e > fol ? 0.45 : 0.06); }
        if (wt == FW_DRIFT) { drN -= n; if (drN <= 0) { drT = rnd() * 2 - 1; drN = sr * (0.25 + rnd() * 0.5); } dr += (drT - dr) * (1 - std::exp(-n / (0.35 * sr))); }
    }
    void process(const Filt& F, float* L, float* R, int n, double f0, double note) {
        if (F.type != type) { reset(); type = F.type; }
        const double mix = F.mix; const int wt = fwarpAllowed(F.type, F.warp) ? F.warp : 0; const double wa = wt ? clamp01(F.wamt) : 0;
        std::memcpy(tL, L, sizeof(float) * size_t(n)); std::memcpy(tR, R, sizeof(float) * size_t(n));
        double rin = 0; for (int i = 0; i < n; i++) rin += double(L[i]) * L[i] + double(R[i]) * R[i];
        if (wa) motion(wt, wa, rin, n);
        if (wt == FW_PING && wa && age == 0) { L[0] += float(wa * 0.8); R[0] += float(wa * 0.8); }
        if (F.type <= FT_MS20) analog(F, L, R, n, note, wt, wa, f0);
        else if (F.type == FT_FORMANT) formant(F, L, R, n, f0, wt, wa);
        else harm(F, L, R, n, f0, wt, wa);
        age += n;
        double rout = 0; for (int i = 0; i < n; i++) rout += double(L[i]) * L[i] + double(R[i]) * R[i];
        const double k = 1 - std::exp(-n / (0.15 * sr)); ri += (rin / n - ri) * k; ro += (rout / n - ro) * k;
        const double target = std::min(2.0, std::max(0.5, std::pow(ri / (ro + 1e-12), 0.25)));
        const double g1 = g0 < 0 ? target : g0;
        for (int i = 0; i < n; i++) {
            const double g = g1 + (target - g1) * (i + 1) / n; double l = L[i] * g, r = R[i] * g;
            if (l > 1.5 || l < -1.5) l = std::tanh(l / 1.5) * 1.5; if (r > 1.5 || r < -1.5) r = std::tanh(r / 1.5) * 1.5;
            L[i] = float(tL[i] + (l - tL[i]) * mix); R[i] = float(tR[i] + (r - tR[i]) * mix);
        }
        g0 = target;
    }
    const float* cutMul(int wt, double wa, double f0, int n) {
        if (!wa || (wt != FW_FM && wt != FW_FOLLOW && wt != FW_DRIFT)) return nullptr;
        if (wt == FW_FM) {
            const double dep = wa * 1.6 * std::min(1.0, std::sqrt(std::max(20.0, f0) / 160)), inc = std::min(0.45, std::max(20.0, f0) / sr) * TWO_PI;
            for (int i = 0; i < n; i++) { fmPh += inc; if (fmPh > TWO_PI) fmPh -= TWO_PI; mul[i] = float(std::pow(2, dep * std::sin(fmPh))); }
        } else {
            const double tgt = wt == FW_FOLLOW ? std::pow(2, wa * 4 * fol) : std::pow(2, wa * 0.75 * dr), a = lastMul;
            for (int i = 0; i < n; i++) mul[i] = float(a + (tgt - a) * (i + 1) / n); lastMul = tgt;
        }
        return mul;
    }
    void analog(const Filt& F, float* L, float* R, int n, double note, int wt, double wa, double f0) {
        double kt = F.key; if (bl) kt += (1 - kt) * clamp01((48 - note) / 12);
        double fc = std::min(0.45 * sr, std::max(15.0, F.cutoff * std::pow(2, kt * (note - 60) / 12)));
        if (bl && f0 < 140 && F.res > 0.25) {
            const double sAmt = std::min(1.0, (F.res - 0.25) / 0.45) * std::min(1.0, (140 - f0) / 40), h = fc / f0;
            if (h >= 1 && h < 32) { const double fl = std::floor(h), fr = h - fl; fc = (fl + fr - sAmt * std::sin(TWO_PI * fr) / TWO_PI) * f0; }
        }
        const float* M = cutMul(wt, wa, f0, n);
        if (wt == FW_SPLIT && wa) {
            std::memcpy(sL, L, sizeof(float) * size_t(n)); std::memcpy(sR, R, sizeof(float) * size_t(n));
            const double sp = std::pow(2, wa * 1.25);
            analogCore(F, L, R, n, fc / sp, s, 0, 0, nullptr, F.res);
            analogCore(F, sL, sR, n, std::min(0.45 * sr, fc * sp), s2, 0, 0, nullptr, F.res);
            for (int i = 0; i < n; i++) { L[i] = (L[i] + sL[i]) * 0.62f; R[i] = (R[i] + sR[i]) * 0.62f; }
            return;
        }
        double res = F.res;
        if (wt == FW_PING && wa) res = res + (0.985 - res) * wa * std::exp(-double(age) / ((0.06 + 0.4 * wa) * sr));
        analogCore(F, L, R, n, fc, s, wt, wa, M, res);
        if (wt == FW_RIPPLE && wa) {
            const Bq cs[3] = {zBq(BQ_PEAK, fc * 1.45, 4, wa * 9, sr), zBq(BQ_PEAK, fc * 2.15, 5, wa * 7, sr), zBq(BQ_PEAK, fc * 0.66, 4, wa * 6, sr)};
            zBqRun(cs, 3, bq, 0, L, n); zBqRun(cs, 3, bq, 6, R, n);
        } else if (wt == FW_TILT && wa) {
            const double kk = 1 - std::exp(-TWO_PI * std::min(0.45 * sr, fc) / sr);
            for (int c = 0; c < 2; c++) { float* X = c ? R : L; const int o = c * 16 + 10; double lp = s[o]; for (int i = 0; i < n; i++) { const double x = X[i]; lp += (x - lp) * kk; X[i] = float(lp * (1 - 0.55 * wa) + (x - lp) * (1 + 1.6 * wa)); } s[o] = float(lp); }
        }
    }
    void analogCore(const Filt& F, float* L, float* R, int n, double fc, float* st, int wt, double wa, const float* M, double resIn) {
        LoopFn loop; const bool hasLoop = loop.set(wt, wa); const double grit = wt == FW_GRIT ? wa : 0, mir = wt == FW_MIRROR ? wa : 0, dcK = 1 - std::exp(-TWO_PI * 12 / sr);
        double res = clamp01(resIn); if (hasLoop || grit) res *= 1 - 0.07 * wa;
        const double g0_ = std::tan(PI * fc / sr), gMax = std::tan(PI * 0.45), drive = F.drive, m = std::min(2.999, std::max(0.0, F.morph * 3));
        const double dg = 1 + drive * 5;
        const int seg = int(std::floor(m)); const double t = m - seg; double w[4] = {0, 0, 0, 0}; w[seg] = 1 - t; w[seg + 1] = t;
        const double w0 = w[0] * (1 - mir) + w[2] * mir, w1 = w[1], w2 = w[2] * (1 - mir) + w[0] * mir, w3 = w[3];
        auto sat = [](double x) { return x / (1 + std::abs(x) * 0.25); };
        if (F.type == FT_SVF || F.type == FT_MS20) {
            const bool ms = F.type == FT_MS20; const double hiT = 1 - 0.45 * clamp01(std::log2(fc / 5000) / 2), rr = res * hiT, k = ms ? 2 - rr * 2.05 : 2 - rr * 1.98;
            double oc = 1; if (hasLoop) oc = wt == FW_RECT ? 1 + 0.55 * wa : wt == FW_CRUSH ? 1 + 0.45 * wa : wt == FW_ASYM ? 1 + 0.3 * wa : 1;
            double a1 = 1 / (1 + g0_ * (g0_ + k)), a2 = g0_ * a1, a3 = g0_ * a2;
            for (int c = 0; c < 2; c++) {
                float* X = c ? R : L; const int o = c * 16; double ic1 = st[o], ic2 = st[o + 1], dc = st[o + 6];
                for (int i = 0; i < n; i++) {
                    if (M) { const double g = std::min(gMax, g0_ * M[i]); a1 = 1 / (1 + g * (g + k)); a2 = g * a1; a3 = g * a2; }
                    double x = X[i] * dg; x = drive > 0 ? std::tanh(x) / std::min(dg, 1 + drive * 2.2) : x;
                    const double v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
                    ic1 = 2 * v1 - ic1; ic2 = 2 * v2 - ic2;
                    if (ms) ic1 = std::max(-1.6, std::min(1.6, ic1 - 0.1 * ic1 * ic1 * ic1)); else ic1 = sat(ic1) + (ic1 - sat(ic1)) * 0.75;
                    if (hasLoop) { const double lw = loop(ic1); dc += (lw - ic1 - dc) * dcK; ic1 = std::max(-2.0, std::min(2.0, lw - dc)); }
                    if (grit) ic1 *= 1 + grit * 0.5 * (rnd() - 0.5);
                    const double lp = v2, bp = v1, hp = x - k * v1 - v2;
                    X[i] = float((w0 * lp + w1 * bp + w2 * hp + w3 * (lp + hp)) * oc);
                }
                st[o] = float(ic1); st[o + 1] = float(ic2); st[o + 6] = float(dc);
            }
        } else {
            const double fr = std::min(0.45, fc / sr), hiT = 1 - 0.5 * clamp01(std::log2(fc / 5000) / 2); const bool diode = F.type == FT_DIODE;
            const double kq = res * (diode ? 3.3 : 3.9) * hiT / (1 + 6 * fr), comp = 1 + kq * 0.45, off = std::tanh(0.15);
            const double lpK = (1 + kq * (1 - 0.45 * std::max(0.0, (res - 0.5) / 0.5))) / 0.9 / (comp * 1.1);
            double G = g0_ / (1 + g0_);
            const double outK = comp / (drive > 0 ? std::min(dg, 1 + drive * 1.5) : 1) * 1.1;
            for (int c = 0; c < 2; c++) {
                float* X = c ? R : L; const int o = c * 16; double s1 = st[o], s2_ = st[o + 1], s3 = st[o + 2], s4 = st[o + 3], y4p = st[o + 4], dc = st[o + 6];
                for (int i = 0; i < n; i++) {
                    if (M) { const double g = std::min(gMax, g0_ * M[i]); G = g / (1 + g); }
                    double fy = y4p; if (hasLoop) { const double lw = loop(fy); dc += (lw - fy - dc) * dcK; fy = lw - dc; } if (grit) fy *= 1 + grit * 0.5 * (rnd() - 0.5);
                    const double fbv = diode ? std::tanh(kq * fy + 0.15) - off : std::tanh(kq * fy);
                    const double u = std::tanh(X[i] * dg * 0.9 - fbv);
                    double v = (u - s1) * G; const double y1 = v + s1; s1 = y1 + v;
                    v = (y1 - s2_) * G; const double y2 = v + s2_; s2_ = y2 + v;
                    v = (y2 - s3) * G; const double y3 = v + s3; s3 = y3 + v;
                    v = (y3 - s4) * G; const double y4 = v + s4; s4 = y4 + v; y4p = y4;
                    const double lp = diode ? y3 : y4, bp = 4 * y2 - 8 * y3 + 4 * y4, hp = u - 4 * y1 + 6 * y2 - 4 * y3 + y4;
                    X[i] = float((w0 * lp * lpK + w1 * bp * 0.7 + w2 * hp + w3 * (lp * lpK + hp)) * outK);
                }
                st[o] = flush(float(s1)); st[o + 1] = flush(float(s2_)); st[o + 2] = flush(float(s3)); st[o + 3] = flush(float(s4)); st[o + 4] = flush(float(y4p)); st[o + 6] = float(dc);
            }
        }
    }
    void harm(const Filt& F, float* L, float* R, int n, double f0, int wt, double wa) {
        const int ty = F.type;
        if (ty == FT_TILT) {
            const float* M = cutMul(wt, wa, f0, n);
            const double fc = std::min(0.45 * sr, std::max(30.0, F.cutoff)), kk0 = 1 - std::exp(-TWO_PI * fc / sr);
            double tl = (F.morph - 0.5) * 2; if (wt == FW_FOLLOW) tl = std::min(1.0, tl + wa * 1.6 * fol);
            for (int c = 0; c < 2; c++) { float* X = c ? R : L; const int o = c * 16; double lp = s[o]; for (int i = 0; i < n; i++) { const double kk = M ? std::min(0.95, kk0 * M[i]) : kk0, x = X[i]; lp += (x - lp) * kk; const double hp = x - lp; X[i] = float(lp * (1 - tl * 0.9) + hp * (1 + tl * 0.9)); } s[o] = float(lp); }
            return;
        }
        if (ty == FT_SPREAD) {
            double mo = F.morph; if (wt == FW_FOLLOW) mo = std::min(1.0, mo + wa * fol); else if (wt == FW_DRIFT) mo = clamp01(mo + wa * 0.35 * dr);
            const double a = -0.25 - mo * 0.7;
            for (int c = 0; c < 2; c++) { float* X = c ? R : L; const int o = c * 24; for (int i = 0; i < n; i++) { double x = X[i]; for (int j = 0; j < 16; j++) { const double z = ap[o + j]; const double y = a * x + z; ap[o + j] = float(x - a * y); x = y; } X[i] = float(x); } }
            return;
        }
        const double stc = wt == FW_STRETCH ? -0.72 * wa : 0, apD = stc ? 4 * (1 - stc) / (1 + stc) : 0;
        double T = std::min(double(RN - 4), std::max(2.0, sr / std::max(20.0, f0)));
        if (wt == FW_DRIFT) T *= std::pow(2, -wa * 0.025 * dr);
        const double Tc = std::max(2.0, T - std::min(apD, T * 0.5));
        const double fmD = wt == FW_FM ? wa * 0.1 * std::min(1.0, std::sqrt(std::max(20.0, f0) / 160)) : 0, fmInc = std::min(0.45, std::max(20.0, f0) / sr) * TWO_PI;
        const double spl = wt == FW_SPLIT ? 1 + wa * 0.035 : 0;
        float* rg = ring.data();
        auto read = [&](int c, double d) { double p = w - d; p = std::fmod(std::fmod(p, double(RN)) + RN, double(RN)); const int i = int(std::floor(p)); const double t = p - i; const double a = rg[c * RN + i], b = rg[c * RN + ((i + 1) & (RN - 1))]; return a + (b - a) * t; };
        auto allp = [&](int c, double x) { const int o = c * 24; for (int j = 0; j < 4; j++) { const double z = ap[o + j], y = stc * x + z; ap[o + j] = float(x - stc * y); x = y; } return x; };
        const int nth = std::max(2, int(std::round(F.n))); const double ratio = std::max(0.25, F.ratio);
        double fbk = std::max(-0.97, std::min(0.97, (F.res - 0.5) * 2 * 0.97));
        auto sgn = [](double x) { return x < 0 ? -1.0 : 1.0; };
        if (wt == FW_FOLLOW) fbk = sgn(fbk == 0 ? 1 : fbk) * std::min(0.97, std::abs(fbk) + (0.97 - std::abs(fbk)) * wa * fol);
        if (wt == FW_PING && wa) fbk = sgn(fbk == 0 ? 1 : fbk) * std::min(0.985, std::abs(fbk) + (0.985 - std::abs(fbk)) * wa * std::exp(-double(age) / ((0.08 + 0.5 * wa) * sr)));
        LoopFn loop; const bool hasLoop = loop.set(wt, wa); const double grit = wt == FW_GRIT ? wa : 0, dcK = 1 - std::exp(-TWO_PI * 12 / sr);
        if (hasLoop || grit) fbk *= 1 - 0.05 * wa;
        const double damp = 1 - std::exp(-TWO_PI * std::min(0.45 * sr, std::max(200.0, F.cutoff > 0 ? F.cutoff : 8000)) / sr);
        for (int i = 0; i < n; i++) {
            double Ti = Tc; if (fmD) { fmPh += fmInc; if (fmPh > TWO_PI) fmPh -= TWO_PI; Ti = Tc * (1 + fmD * std::sin(fmPh)); }
            for (int c = 0; c < 2; c++) {
                float* X = c ? R : L; const double x = X[i]; double y;
                if (ty == FT_COMB) {
                    double d = read(c, Ti / ratio); if (stc) d = allp(c, d);
                    const int o = c * 16; s[o] += float((d - s[o]) * damp); double fv = s[o];
                    if (hasLoop) { const double lw = loop(fv); s[o + 6] += float(lw - fv - s[o + 6]) * float(dcK); fv = lw - s[o + 6]; } if (grit) fv *= 1 + grit * 0.6 * (rnd() - 0.5);
                    y = x + fbk * fv; if (spl) y += 0.5 * fbk * read(c, Ti * spl / ratio);
                    y *= (1 - std::abs(fbk) * 0.6);
                    rg[c * RN + w] = float(std::max(-2.0, std::min(2.0, x + fbk * fv))); X[i] = float(y); continue;
                }
                double dsum;
                if (ty == FT_NTH) { dsum = 0; for (int k = 1; k < nth; k++) dsum += read(c, k * Ti / nth); if (spl) { double d2 = 0; for (int k = 1; k < nth; k++) d2 += read(c, k * Ti * spl / nth); dsum = (dsum + d2) * 0.5; } }
                else { dsum = read(c, Ti / 2); if (spl) dsum = (dsum + read(c, Ti * spl / 2)) * 0.5; }
                if (stc) dsum = allp(c, dsum);
                if (ty == FT_ODD) y = 0.5 * (x - dsum); else if (ty == FT_EVEN) y = 0.5 * (x + dsum); else y = (x + dsum) / nth;
                rg[c * RN + w] = float(x); X[i] = float(y);
            }
            w = (w + 1) & (RN - 1);
        }
    }
    void formant(const Filt& F, float* L, float* R, int n, double f0, int wt, double wa) {
        double vf = F.vf, vo = F.vo;
        if (wt == FW_FOLLOW) vo = std::min(1.0, vo + wa * 0.7 * fol);
        if (wt == FW_DRIFT) { vf = clamp01(vf + wa * 0.22 * dr); vo = clamp01(vo + wa * 0.15 * std::sin(dr * 2.3)); }
        Vowel v; zVowel(vf, vo, v); const double size = std::pow(2, F.size * 0.5), wid = std::pow(2, (F.res - 0.5) * -2);
        double ff[6]; for (int j = 0; j < 4; j++) ff[j] = v.f[j] * size; ff[4] = 4300 * size;
        const double bw1 = zFormantMod(wt, wa, ff);
        if (wt == FW_JITTER && wa) { for (int j = 0; j < 4; j++) { jit[j + 4] += float(((rnd() * 2 - 1) - jit[j + 4]) * 0.08); jit[j] += (jit[j + 4] - jit[j]) * 0.15f; ff[j] *= 1 + jit[j] * wa * 0.07; } }
        double co[15]; static const double BW[5] = {70, 95, 140, 200, 260}; const double T = 1 / sr;
        for (int j = 0; j < 5; j++) {
            double f = ff[j]; if (j == 0) f = std::max(f, f0 * 1.1);
            f = std::min(0.42 * sr, std::max(60.0, f));
            double bw = BW[j] * wid * (j == 0 ? bw1 : 1); bw = std::sqrt(bw * bw + (0.35 * f0) * (0.35 * f0));
            const double C = -std::exp(-TWO_PI * bw * T), Bb = 2 * std::exp(-PI * bw * T) * std::cos(TWO_PI * f * T), A = 1 - Bb - C;
            co[j * 3] = A; co[j * 3 + 1] = Bb; co[j * 3 + 2] = C;
        }
        const double nas = wt == FW_NASAL ? wa : 0;
        double nA = 1, nB = 0, nC = 0, zA = 1, zB = 0, zC = 0;
        if (nas) {
            const double fp = 270, fz = 270 + 260 * nas, bp = 90, bz = 90;
            nC = -std::exp(-TWO_PI * bp * T); nB = 2 * std::exp(-PI * bp * T) * std::cos(TWO_PI * fp * T); nA = 1 - nB - nC;
            const double C2 = -std::exp(-TWO_PI * bz * T), B2 = 2 * std::exp(-PI * bz * T) * std::cos(TWO_PI * fz * T), A2 = 1 - B2 - C2;
            zA = 1 / A2; zB = -B2 / A2; zC = -C2 / A2;
        }
        double pin = 0, pout = 0; const double hz0 = std::max(30.0, f0); const int kMax = std::min(80, int(std::floor(9000 / hz0)));
        for (int k = 1; k <= kMax; k++) {
            const double ww = TWO_PI * hz0 * k * T, c1 = std::cos(ww), s1 = std::sin(ww), c2 = std::cos(2 * ww), s2w = std::sin(2 * ww); double h = 1;
            for (int j = 0; j < 5; j++) { const double A = co[j * 3], Bb = co[j * 3 + 1], C = co[j * 3 + 2], re = 1 - Bb * c1 - C * c2, im = Bb * s1 + C * s2w; h *= A / std::hypot(re, im); }
            if (nas) { h *= nA / std::hypot(1 - nB * c1 - nC * c2, nB * s1 + nC * s2w); h *= std::hypot(zA + zB * c1 + zC * c2, -(zB * s1 + zC * s2w)); }
            const double e = 1.0 / (k * k); pin += e; pout += h * h * e;
        }
        const double tgOut = std::sqrt(pin / (pout + 1e-12)) * 0.8;
        if (!(fOut > 0)) fOut = tgOut; const double out0 = fOut; fOut = tgOut;
        const double br = wt == FW_BREATH ? wa : 0, eK = 1 - std::exp(-1 / (0.01 * sr)), tK = 1 - std::exp(-TWO_PI * 2500 / sr);
        const double ckA = wt == FW_CREAK ? wa : 0, ckInc = std::max(20.0, f0) * 0.5 / sr;
        if (ckA) for (int i = 0; i < n; i++) { ck += ckInc * ckJ; if (ck >= 1) { ck -= 1; ckJ = 0.75 + rnd() * 0.5; } mul[i] = float(1 - ckA * 0.9 * (1 - std::exp(-ck * 9))); }
        for (int c = 0; c < 2; c++) {
            float* X = c ? R : L; const int o = c * 16;
            for (int i = 0; i < n; i++) {
                double x = X[i];
                if (br) { const double ax = std::abs(x); s[o + 12] += float((ax - s[o + 12]) * eK); s[o + 13] += float((x - s[o + 13]) * tK); x = (x * (1 - 0.5 * br) + s[o + 13] * 0.5 * br) * (1 - 0.55 * br * br) + (rnd() * 2 - 1) * s[o + 12] * br * 2.4; }
                if (nas) {
                    const double z1 = s2[o], z2 = s2[o + 1], yz = zA * x + zB * z1 + zC * z2; s2[o + 1] = float(z1); s2[o] = float(x);
                    const double p1 = s2[o + 2], p2 = s2[o + 3], yp = nA * yz + nB * p1 + nC * p2; s2[o + 3] = float(p1); s2[o + 2] = float(yp); x = yp;
                }
                double y = x;
                for (int j = 4; j >= 0; j--) { const int q = o + j * 2; const double y1 = s[q], y2 = s[q + 1], yy = co[j * 3] * y + co[j * 3 + 1] * y1 + co[j * 3 + 2] * y2; s[q + 1] = float(y1); s[q] = std::abs(yy) < 1e-20 ? 0.f : float(yy); y = yy; }
                X[i] = float(y * (out0 + (tgOut - out0) * (i + 1) / n) * (ckA ? mul[i] : 1));
            }
        }
    }
};

} // namespace zc
