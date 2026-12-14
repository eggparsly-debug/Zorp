// FX: per-voice distortion chain (pre-EQ, Cycle, Drive, Tone, Cab, Blend), mix FX (delay, reverb/chorus, flanger/phaser),
// 3-band compressor, master EQ + width.
#pragma once
#include "ZParams.h"

namespace zc {

struct FxCoefs { Bq pre[2], tone[3], cab[5]; int ncab = 0; };
inline void zFxCoefs(const Params& P, double f0, double sr, FxCoefs& o) {
    const double m = std::pow(2, P.xcab.mic * 0.7);
    o.pre[0] = zBq(BQ_HP, std::min(1500.0, std::max(20.0, f0 * (0.5 + P.xpre.tight * 2.5))), 0.75, 0, sr);
    o.pre[1] = zBq(BQ_PEAK, P.xpre.pushF > 0 ? P.xpre.pushF : 900, 0.8, P.xpre.push * 12, sr);
    o.tone[0] = zBq(BQ_LS, 120, 0.7, P.xtone.bass, sr); o.tone[1] = zBq(BQ_PEAK, P.xtone.midF > 0 ? P.xtone.midF : 800, 0.9, P.xtone.mid, sr); o.tone[2] = zBq(BQ_HS, 3200, 0.7, P.xtone.treble, sr);
    switch (P.xcab.type) {
        case 0: o.ncab = 4; o.cab[0] = zBq(BQ_HP, 90, 0.7, 0, sr); o.cab[1] = zBq(BQ_PEAK, 1600, 1, 3, sr); o.cab[2] = zBq(BQ_LP, 6000 * m, 0.7, 0, sr); o.cab[3] = zBq(BQ_LP, 6500 * m, 0.55, 0, sr); break;
        case 2: o.ncab = 3; o.cab[0] = zBq(BQ_HP, 100, 0.7, 0, sr); o.cab[1] = zBq(BQ_PEAK, 3000, 0.9, 3, sr); o.cab[2] = zBq(BQ_LP, 9500 * m, 0.7, 0, sr); break;
        case 3: o.ncab = 4; o.cab[0] = zBq(BQ_HP, 70, 0.7, 0, sr); o.cab[1] = zBq(BQ_PEAK, 400, 0.9, 2, sr); o.cab[2] = zBq(BQ_LP, 2900 * m, 0.7, 0, sr); o.cab[3] = zBq(BQ_LP, 3400 * m, 0.6, 0, sr); break;
        default: o.ncab = 5; o.cab[0] = zBq(BQ_HP, 75, 0.7, 0, sr); o.cab[1] = zBq(BQ_PEAK, 110, 1.2, 4, sr); o.cab[2] = zBq(BQ_PEAK, 2400, 1.4, -3, sr); o.cab[3] = zBq(BQ_LP, 4800 * m, 0.75, 0, sr); o.cab[4] = zBq(BQ_LP, 5300 * m, 0.6, 0, sr);
    }
}

// ---------------------------------------------------------------- Cycle
class ZCycle {
public:
    static constexpr int RN = 8192;
    std::vector<float> ring, tab; int w = 0, nt = 0, k = 0, hold = 0, sh = 0, since = 999; double ph = 0, yl = 0, yr = 0, ri = 1e-6, ro = 1e-6, T = 100, fac = 1, prevX = 0; bool rev = false; ZRand rnd{77}; double sr = 44100;
    ZCycle() : ring(size_t(RN) * 2, 0.f), tab(2 * 8 * 256, 0.f) {}
    void capture(double Tc) {
        const int slot = nt % 8;
        for (int c = 0; c < 2; c++) { const int o = (c * 8 + slot) * 256; for (int j = 0; j < 256; j++) { double p = w - Tc + j * Tc / 256; p = std::fmod(std::fmod(p, double(RN)) + RN, double(RN)); const int i = int(std::floor(p)); const double t = p - i; const double a = ring[size_t(c * RN + i)], b = ring[size_t(c * RN + ((i + 1) & (RN - 1)))]; tab[size_t(o + j)] = float(a + (b - a) * t); } }
        nt++;
    }
    double rd(int c, int back, double p) const { const int slot = (((nt - 1 - back) % 8) + 8) % 8, o = (c * 8 + slot) * 256; const double f = (p - std::floor(p)) * 256; const int i = int(f); const double t = f - i; return tab[size_t(o + (i & 255))] + (tab[size_t(o + ((i + 1) & 255))] - tab[size_t(o + (i & 255))]) * t; }
    void process(const XCyc& C, float* L, float* R, int n, double f0) {
        const int proc = C.proc, Nn = std::max(2, int(std::round(C.n))); const double chaos = C.chaos, mix = C.mix;
        const double inc = std::max(20.0, f0) / sr;
        double rin = 0, rout = 0;
        for (int i = 0; i < n; i++) {
            const double xl = L[i], xr = R[i];
            ring[size_t(w)] = float(xl); ring[size_t(RN + w)] = float(xr); w = (w + 1) & (RN - 1);
            T += 1;
            ph += inc * fac; bool boundary = false;
            if (ph >= 1) { ph -= 1; boundary = true; }
            if (chaos > 0.05 && prevX <= 0 && xl > 0 && ph > 0.5 * (1 - chaos) && rnd.next() < chaos) { ph = 0; boundary = true; }
            prevX = xl;
            if (boundary) {
                const double Tc = std::min(double(RN - 4), std::max(8.0, chaos > 0.05 ? T : 1 / inc)); capture(Tc); T = 0; k++; since = 0;
                fac = 1 + chaos * (rnd.next() - 0.5) * 0.8;
                if (proc == 4 || proc == 1) { if (k % Nn == 0) hold = nt - 1; }
                if (proc == 6) { sh = int(std::floor(rnd.next() * std::min(6, nt))); rev = rnd.next() < 0.35; }
            }
            if (nt < 2) { L[i] = float(xl); R[i] = float(xr); continue; }
            double a, b;
            auto back = [&](int idx) { return std::max(0, nt - 1 - idx); };
            switch (proc) {
                case 0: a = rd(0, 0, ph * Nn); b = rd(1, 0, ph * Nn); break;
                case 1: { const int bk = back(hold); const double p = ((k % Nn) + ph) / Nn; a = rd(0, bk, p); b = rd(1, bk, p); break; }
                case 2: { a = 0; b = 0; double ws = 0; for (int h = 1; h <= Nn + 1; h++) { const double wgt = 1.0 / h; a += rd(0, 0, ph * h) * wgt; b += rd(1, 0, ph * h) * wgt; ws += wgt; } a /= ws * 0.6; b /= ws * 0.6; break; }
                case 3: { a = 0; b = 0; const int m = std::min({Nn, nt, 8}); for (int bk = 0; bk < m; bk++) { a += rd(0, bk, ph); b += rd(1, bk, ph); } a /= m; b /= m; break; }
                case 4: { const int bk = back(hold); a = rd(0, bk, ph); b = rd(1, bk, ph); break; }
                case 5: { const double g = (k % Nn == Nn - 1) ? 0 : 1; a = xl * g; b = xr * g; break; }
                case 6: { const double p = rev ? 1 - ph : ph; a = rd(0, sh, p); b = rd(1, sh, p); break; }
                default: { a = 0; b = 0; double am = 1, ws = 0; for (int d = 0; d < std::min(4, Nn); d++) { const double s = std::pow(3, d); a += rd(0, 0, ph * s) * am; b += rd(1, 0, ph * s) * am; ws += am; am *= 0.55; } a /= ws * 0.7; b /= ws * 0.7; }
            }
            if (chaos < 0.5 && since < 24) { const double kk = 0.15 + since / 30.0; a = yl + (a - yl) * kk; b = yr + (b - yr) * kk; }
            since++; yl = a; yr = b;
            rin += xl * xl + xr * xr; rout += a * a + b * b;
            L[i] = float(xl + (a - xl) * mix); R[i] = float(xr + (b - xr) * mix);
        }
        ri += (rin / n - ri) * (1 - std::exp(-n / (0.2 * sr))); ro += (rout / n - ro) * (1 - std::exp(-n / (0.2 * sr)));
        const double g = std::min(2.5, std::max(0.4, std::sqrt(ri / (ro + 1e-12))));
        const float gm = float(1 + (g - 1) * mix); for (int i = 0; i < n; i++) { L[i] *= gm; R[i] *= gm; }
    }
};

// ---------------------------------------------------------------- per-voice distortion chain
class ZDist {
public:
    float st[64] = {}; ZCycle cyc; std::vector<float> dryL, dryR, loL, loR; double prev[6] = {}, lp[8] = {}, env = 0, ri = 1e-6, ro = 1e-6, holdv[2] = {}, bl[4] = {}, bsp[4] = {}; int hc = 0; double sr = 44100;
    ZDist() : dryL(1024), dryR(1024), loL(1024), loR(1024) {}
    void reset() { std::fill(std::begin(st), std::end(st), 0.f); cyc = ZCycle(); cyc.sr = sr; std::fill(std::begin(prev), std::end(prev), 0.0); std::fill(std::begin(lp), std::end(lp), 0.0); env = 0; ri = ro = 1e-6; holdv[0] = holdv[1] = 0; hc = 0; std::fill(std::begin(bl), std::end(bl), 0.0); std::fill(std::begin(bsp), std::end(bsp), 0.0); }
    static bool active(const Params& P) { return P.xpre.on || P.xcyc.on || P.xdrv.on || P.xtone.on || P.xcab.on || P.xblend.on; }
    void process(const Params& P, const FxCoefs& co, float* L, float* R, int n, double f0, double vel) {
        std::memcpy(dryL.data(), L, sizeof(float) * size_t(n)); std::memcpy(dryR.data(), R, sizeof(float) * size_t(n));
        if (P.xpre.on) { zBqRun(co.pre, 2, st, 0, L, n); zBqRun(co.pre, 2, st, 4, R, n); }
        const bool split = P.guard.basslock && (P.xdrv.on || P.xcyc.on);
        if (split) {
            const double k = 1 - std::exp(-TWO_PI * 150 / sr);
            for (int i = 0; i < n; i++) { bsp[0] += (L[i] - bsp[0]) * k; bsp[1] += (bsp[0] - bsp[1]) * k; loL[size_t(i)] = float(bsp[1]); L[i] -= float(bsp[1]); bsp[2] += (R[i] - bsp[2]) * k; bsp[3] += (bsp[2] - bsp[3]) * k; loR[size_t(i)] = float(bsp[3]); R[i] -= float(bsp[3]); }
        }
        if (P.xcyc.on) cyc.process(P.xcyc, L, R, n, f0);
        if (P.xdrv.on) drive(P.xdrv, L, R, n, vel);
        if (P.xtone.on) { zBqRun(co.tone, 3, st, 8, L, n); zBqRun(co.tone, 3, st, 14, R, n); }
        if (P.xcab.on) { zBqRun(co.cab, co.ncab, st, 20, L, n); zBqRun(co.cab, co.ncab, st, 32, R, n); }
        if (split) for (int i = 0; i < n; i++) { L[i] += loL[size_t(i)]; R[i] += loR[size_t(i)]; }
        if (P.xblend.on) { const double bl_ = P.xblend.blend, out = std::pow(10, P.xblend.out / 20); for (int i = 0; i < n; i++) { L[i] = float((L[i] + dryL[size_t(i)] * bl_) * out); R[i] = float((R[i] + dryR[size_t(i)] * bl_) * out); } }
    }
    void drive(const XDrv& D, float* L, float* R, int n, double vel) {
        const int ch = D.chr; const double dr = clamp01(D.drive * (1 - D.vel + D.vel * vel));
        const int stages = std::max(1, std::min(3, int(std::round(D.stages)))); const double gT = 1 + dr * dr * (ch == 4 ? 8 : ch == 0 ? 120 : 60), g = std::pow(gT, 1.0 / stages);
        const double gateDb = D.gate; const bool gateOn = gateDb > -88; const double ka = 1 - std::exp(-1 / (0.002 * sr)), kr = 1 - std::exp(-1 / (0.06 * sr));
        const double kInter = 1 - std::exp(-TWO_PI * 7000 / sr), kBass = 1 - std::exp(-TWO_PI * 150 / sr);
        const double bits = std::pow(2, 14 - dr * 11); const int hold = std::max(1, int(std::round(1 + dr * 14)));
        double fb = 0, fbc = 0;
        auto sh = [&](double x) {
            switch (ch) {
                case 0: return zTanh(x * g);
                case 1: return zTanh(x * g + 0.25) - 0.2449;
                case 2: { const double y = x * g * 1.5 + fb; return (y > 1 ? 1 : y < -1 ? -1 : y) - fbc; }
                case 4: { const double y = x * g; return y / (1 + std::abs(y)); }
                case 5: return std::sin(x * g * 1.2);
                default: return zTanh(x * g);
            }
        };
        double rin = 0, rout = 0;
        for (int c = 0; c < 2; c++) {
            float* X = c ? R : L;
            for (int i = 0; i < n; i++) {
                double x = X[i]; rin += x * x;
                if (c == 0) { const double a = std::max(std::abs(L[i]), std::abs(R[i])); env += (a - env) * (a > env ? ka : kr); }
                if (ch == 2) { fb = 0.3 * (1 - std::min(1.0, env * 4)); fbc = fb > 1 ? 1 : fb; }
                double low = 0;
                if (ch == 3) { bl[c] += (x - bl[c]) * kBass; low = bl[c]; x -= low; }
                for (int s = 0; s < stages; s++) {
                    const int pi = c * 3 + s; const double mid = 0.5 * (prev[pi] + x); prev[pi] = x;
                    x = 0.5 * (sh(mid) + sh(x));
                    if (stages > 1) { const int q = c * 4 + s; lp[q] += (x - lp[q]) * kInter; x = lp[q]; }
                }
                if (ch == 5) { if (c == 0) { if (++hc >= hold) hc = 0; } if (hc == 0) holdv[c] = std::round(x * bits) / bits; x = holdv[c]; }
                if (ch == 3) x = low * 1.2 + x * 0.8;
                if (gateOn) { const double edb = 20 * std::log10(env + 1e-9); if (edb < gateDb) x *= std::max(0.0, 1 - (gateDb - edb) / 12); }
                X[i] = float(x); rout += x * x;
            }
        }
        const double k = 1 - std::exp(-n / (0.25 * sr)); ri += (rin / n - ri) * k; ro += (rout / n - ro) * k;
        const float gm = float(std::min(4.0, std::max(0.1, std::sqrt(ri / (ro + 1e-12)))) * std::pow(10, D.level / 20));
        for (int i = 0; i < n; i++) { L[i] *= gm; R[i] *= gm; }
    }
};

// ---------------------------------------------------------------- mix FX
class ZDelay {
public:
    static constexpr int N = 1 << 18; std::vector<float> L, R; int w = 0; double lpL = 0, lpR = 0, t = 0; double sr = 44100;
    ZDelay() : L(N, 0.f), R(N, 0.f) {}
    void prepare(double s) { sr = s; t = 0.3 * sr; }
    void process(const XDly& D, float* XL, float* XR, int n, double bpm) {
        const double want = D.sync ? (60 / bpm) * (D.div > 0 ? D.div : 1) * (D.dotted ? 1.5 : 1) : (D.time > 0 ? D.time : 0.3);
        const double tgt = std::min(double(N - 4), std::max(8.0, want * sr)), fb = std::min(0.95, std::max(0.0, D.fb)), mix = D.mix; const bool ping = D.ping;
        const double kl = 1 - std::exp(-TWO_PI * (D.tone > 0 ? D.tone : 6000) / sr);
        for (int i = 0; i < n; i++) {
            t += (tgt - t) * 0.0005;
            double p = w - t; if (p < 0) p += N; const int j = int(std::floor(p)); const double f = p - j; const int j1 = (j + 1) & (N - 1);
            const double dl = L[size_t(j)] + (L[size_t(j1)] - L[size_t(j)]) * f, dr = R[size_t(j)] + (R[size_t(j1)] - R[size_t(j)]) * f;
            lpL += (dl - lpL) * kl; lpR += (dr - lpR) * kl;
            const double xl = XL[i], xr = XR[i];
            const double inL = ping ? 0.5 * (xl + xr) : xl, inR = ping ? 0 : xr;
            L[size_t(w)] = float(std::tanh(inL + (ping ? lpR : lpL) * fb)); R[size_t(w)] = float(std::tanh(inR + (ping ? lpL : lpR) * fb));
            XL[i] = float(xl + lpL * mix); XR[i] = float(xr + lpR * mix);
            w = (w + 1) & (N - 1);
        }
    }
};
class ZReverb {
public:
    struct CB { std::vector<float> b; int i = 0, len = 0; double f = 0; };
    struct AP { std::vector<float> b; int i = 0; };
    CB c[2][8]; AP a[2][4]; std::vector<float> pd, ch; int pw = 0, cw = 0; double cph = 0, sr = 44100;
    void prepare(double s) {
        sr = s; const double sc = sr / 44100; static const int cl[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617}, al[4] = {556, 441, 341, 225};
        for (int h = 0; h < 2; h++) { for (int k = 0; k < 8; k++) { c[h][k].b.assign(size_t(std::ceil((cl[k] + h * 23) * sc * 1.6) + 8), 0.f); c[h][k].i = 0; c[h][k].f = 0; c[h][k].len = int(std::round((cl[k] + h * 23) * sc)); } for (int k = 0; k < 4; k++) { a[h][k].b.assign(size_t(std::round((al[k] + h * 23) * sc) + 2), 0.f); a[h][k].i = 0; } }
        pd.assign(size_t(std::round(0.25 * sr)) * 2, 0.f); pw = 0; ch.assign(1 << 13, 0.f); cw = 0; cph = 0;
    }
    void process(const XRev& V, float* L, float* R, int n) {
        const double mix = V.mix;
        if (V.mode == 1) {
            const int Nn = int(ch.size() / 2); const double rate = V.rate, depth = V.depth * 0.006 * sr, base = 0.012 * sr, width = V.width;
            for (int i = 0; i < n; i++) {
                const double xl = L[i], xr = R[i]; ch[size_t(cw)] = float(xl); ch[size_t(Nn + cw)] = float(xr);
                cph += rate / sr; if (cph > 1) cph -= 1;
                double yl = 0, yr = 0;
                auto rd = [&](int o, double d) { double p = cw - d; if (p < 0) p += Nn; const int j = int(std::floor(p)); const double f = p - j; return ch[size_t(o + j)] + (ch[size_t(o + ((j + 1) % Nn))] - ch[size_t(o + j)]) * f; };
                for (int v = 0; v < 3; v++) { const double ph = TWO_PI * (cph + v / 3.0), dl = base + depth * (1 + std::sin(ph)) * 0.5, dr = base + depth * (1 + std::sin(ph + PI / 2 * width)) * 0.5; yl += rd(0, dl); yr += rd(Nn, dr); }
                L[i] = float(xl + (yl / 3 - xl) * mix * 0.9); R[i] = float(xr + (yr / 3 - xr) * mix * 0.9);
                cw = (cw + 1) % Nn;
            }
            return;
        }
        const double size = 0.4 + V.size * 0.6, fbk = 0.7 + std::min(0.28, V.decay * 0.28), damp = V.damp * 0.85, width = V.width;
        const int pdN = int(pd.size() / 2), pre = std::min(pdN - 1, int(std::round(V.pre * sr)));
        for (int i = 0; i < n; i++) {
            const double xl = L[i], xr = R[i];
            pd[size_t(pw)] = float(xl); pd[size_t(pdN + pw)] = float(xr);
            int rp = pw - pre; if (rp < 0) rp += pdN; pw = (pw + 1) % pdN;
            const double inp = (pd[size_t(rp)] + pd[size_t(pdN + rp)]) * 0.015;
            double out[2];
            for (int h = 0; h < 2; h++) {
                double s = 0;
                for (auto& cb : c[h]) { const int len = std::max(8, int(std::round(cb.len * size))); const double y = cb.b[size_t(cb.i)]; cb.f = y * (1 - damp) + cb.f * damp; cb.b[size_t(cb.i)] = float(inp + cb.f * fbk); cb.i = (cb.i + 1) % len; s += y; }
                for (auto& ap : a[h]) { const double y = ap.b[size_t(ap.i)]; ap.b[size_t(ap.i)] = float(s + y * 0.5); s = y - s * 0.5; ap.i = (ap.i + 1) % int(ap.b.size()); }
                out[h] = s;
            }
            const double wl = out[0] * (0.5 + width / 2) + out[1] * (0.5 - width / 2), wr = out[1] * (0.5 + width / 2) + out[0] * (0.5 - width / 2);
            L[i] = float(xl * (1 - mix * 0.5) + wl * mix); R[i] = float(xr * (1 - mix * 0.5) + wr * mix);
        }
    }
};
class ZFlange {
public:
    static constexpr int N = 2048; float b[N * 2] = {}; int w = 0; double ph = 0, ap[48] = {}, fbv[2] = {}, sr = 44100;
    void process(const XFlg& F, float* L, float* R, int n) {
        const double mix = F.mix, rate = F.rate, depth = F.depth, fb = std::max(-0.92, std::min(0.92, (F.fb - 0.5) * 2 * 0.92));
        if (F.mode == 1) {
            const int stages = std::max(2, std::min(12, int(std::round(F.stages)))); const double center = F.center > 0 ? F.center : 800;
            for (int i = 0; i < n; i++) {
                ph += rate / sr; if (ph > 1) ph -= 1;
                for (int c = 0; c < 2; c++) {
                    float* X = c ? R : L; const double x = X[i], m = std::sin(TWO_PI * (ph + c * 0.25)), fc = std::min(0.4 * sr, center * std::pow(2, m * depth * 2.5));
                    const double t = std::tan(PI * fc / sr), a = (t - 1) / (t + 1);
                    double y = x + fbv[c] * fb;
                    for (int s = 0; s < stages; s++) { const int q = c * 12 + s; const double z = ap[q], o = a * y + z; ap[q] = y - a * o; y = o; }
                    fbv[c] = std::tanh(y); X[i] = float(x * (1 - mix * 0.5) + y * mix * 0.5);
                }
            }
            return;
        }
        const double base = F.delay * 0.008 * sr + 8, dep = depth * 0.004 * sr;
        for (int i = 0; i < n; i++) {
            ph += rate / sr; if (ph > 1) ph -= 1;
            for (int c = 0; c < 2; c++) {
                float* X = c ? R : L; const double x = X[i], d = base + dep * (1 + std::sin(TWO_PI * (ph + c * 0.25))) * 0.5;
                double p = w - d; if (p < 0) p += N; const int j = int(std::floor(p)); const double f = p - j, y = b[c * N + j] + (b[c * N + ((j + 1) % N)] - b[c * N + j]) * f;
                b[c * N + w] = float(std::tanh(x + y * fb));
                X[i] = float(x * (1 - mix * 0.5) + y * mix * 0.7);
            }
            w = (w + 1) % N;
        }
    }
};
class ZComp {
public:
    double s[8] = {}, env[3] = {}, gd[3] = {}, gl[3] = {1, 1, 1}, dbv[3] = {-90, -90, -90}, mIn[3] = {-90, -90, -90}, mOut[3] = {-90, -90, -90}, mGr[3] = {}, pk[3] = {}, sr = 44100;
    void process(float* L, float* R, int n, const Comp& C) {
        if (!C.on) { for (int b = 0; b < 3; b++) { mIn[b] = -90; mOut[b] = -90; mGr[b] = 0; } return; }
        auto co = [&](double f, double* o) { const double g = std::tan(PI * f / sr), k = std::sqrt(2.0), a1 = 1 / (1 + g * (g + k)); o[0] = a1; o[1] = g * a1; o[2] = g * g * a1; };
        double c1[3], c2[3]; co(C.x1 > 0 ? C.x1 : 200, c1); co(C.x2 > 0 ? C.x2 : 3000, c2);
        const double at = std::exp(-1 / (std::max(0.0005, C.att) * sr)), rl = std::exp(-1 / (std::max(0.005, C.rel) * sr)), mix = C.mix;
        double T[3][4], G[3]; const double fa = std::exp(-1 / (0.0003 * sr));
        for (int b = 0; b < 3; b++) { T[b][0] = C.th[b]; T[b][1] = 1 - 1 / (1 / (1 - 0.95 * C.rh[b])); T[b][2] = C.tl[b]; T[b][3] = 1 - 1 / (1 / (1 - 0.95 * C.rl[b])); G[b] = C.g[b]; }
        auto lp = [&](double x, const double* c, int o) { const double v3 = x - s[o + 1], v1 = c[0] * s[o] + c[1] * v3, v2 = s[o + 1] + c[1] * s[o] + c[2] * v3; s[o] = 2 * v1 - s[o]; s[o + 1] = 2 * v2 - s[o + 1]; return v2; };
        double pin[3] = {-90, -90, -90}, pout[3] = {-90, -90, -90}, pgr[3] = {0, 0, 0};
        for (int i = 0; i < n; i++) {
            const double xl = L[i], xr = R[i];
            const double ll = lp(xl, c1, 0), lr = lp(xr, c1, 2), rlx = xl - ll, rrx = xr - lr, ml = lp(rlx, c2, 4), mr = lp(rrx, c2, 6);
            const double bl[3] = {ll, ml, rlx - ml}, br[3] = {lr, mr, rrx - mr};
            double ol = 0, orr = 0;
            for (int b = 0; b < 3; b++) {
                const double lvl = std::max(std::abs(bl[b]), std::abs(br[b])), e = env[b];
                env[b] = lvl > e ? at * e + (1 - at) * lvl : rl * e + (1 - rl) * lvl;
                const double pe = pk[b]; pk[b] = lvl > pe ? fa * pe + (1 - fa) * lvl : rl * pe + (1 - rl) * lvl;
                if ((i & 3) == 0) {
                    const double db = 20 * std::log10(env[b] + 1e-9), dbf = 20 * std::log10(pk[b] + 1e-9); double gdb = 0;
                    if (db > T[b][0]) gdb -= (db - T[b][0]) * T[b][1];
                    else if (dbf < T[b][2] && dbf > -72) gdb += std::min(18.0, (T[b][2] - dbf) * T[b][3]) * std::min(1.0, (dbf + 72) / 12);
                    gd[b] = gdb; gl[b] = std::pow(10, gdb / 20) * G[b]; dbv[b] = db;
                }
                ol += bl[b] * gl[b]; orr += br[b] * gl[b];
                if (dbv[b] > pin[b]) pin[b] = dbv[b]; const double od = dbv[b] + gd[b] + 20 * std::log10(G[b] + 1e-9); if (od > pout[b]) pout[b] = od; if (std::abs(gd[b]) > std::abs(pgr[b])) pgr[b] = gd[b];
            }
            L[i] = float(xl + (ol - xl) * mix); R[i] = float(xr + (orr - xr) * mix);
        }
        for (int b = 0; b < 3; b++) { mIn[b] = std::max(pin[b], mIn[b] - 1.2); mOut[b] = std::max(pout[b], mOut[b] - 1.2); mGr[b] = pgr[b]; }
    }
};
class ZMasterEQ {
public:
    double key[7] = {1e9}; Bq c[3]; float z[6][4] = {}; double w = 1, sr = 44100;
    void process(const MEq& E, float* L, float* R, int n) {
        const double k[7] = {E.low, E.lowF, E.mid, E.midF, E.midQ, E.high, E.highF};
        if (std::memcmp(k, key, sizeof k) != 0) { std::memcpy(key, k, sizeof k); c[0] = zBq(BQ_LS, E.lowF, 0.707, E.low, sr); c[1] = zBq(BQ_PEAK, E.midF, E.midQ, E.mid, sr); c[2] = zBq(BQ_HS, E.highF, 0.707, E.high, sr); }
        for (int b = 0; b < 3; b++) {
            const double g = b == 0 ? E.low : b == 1 ? E.mid : E.high; if (!g || std::abs(g) < 0.05) continue;
            const Bq& q = c[b];
            for (int ch = 0; ch < 2; ch++) { float* x = ch ? R : L; float* zz = z[b * 2 + ch]; double x1 = zz[0], x2 = zz[1], y1 = zz[2], y2 = zz[3]; for (int i = 0; i < n; i++) { const double xi = x[i], y = q[0] * xi + q[1] * x1 + q[2] * x2 - q[3] * y1 - q[4] * y2; x2 = x1; x1 = xi; y2 = y1; y1 = y; x[i] = float(y); } zz[0] = float(x1); zz[1] = float(x2); zz[2] = flush(float(y1)); zz[3] = flush(float(y2)); }
        }
        const double tw = std::min(2.0, std::max(0.0, E.width)), w0 = w; w = tw;
        if (std::abs(tw - 1) > 1e-3 || std::abs(w0 - 1) > 1e-3)
            for (int i = 0; i < n; i++) { const double ww = w0 + (tw - w0) * (i + 1) / n, m = (L[i] + R[i]) * 0.5, sd = (L[i] - R[i]) * 0.5 * ww, g = ww > 1 ? 1 / std::sqrt(1 + (ww - 1) * 0.5) : 1; L[i] = float((m + sd) * g); R[i] = float((m - sd) * g); }
    }
};

} // namespace zc
