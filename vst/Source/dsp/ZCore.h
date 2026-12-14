// Zorp DSP core — a line-by-line port of the prototype's engine.js helpers (no JUCE).
// Names follow engine.js (zCurve, zShapeCoefs …) so the two can be read side by side.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace zc {

constexpr double PI = 3.14159265358979323846, TWO_PI = 2 * PI;
constexpr int N = 2048, H = 512, B = 1025, TBL = 2048, NB = 48, KMAX = 400, CARD_K = 400;

// ---------------------------------------------------------------- small helpers
inline double clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
inline double clampd(double x, double lo, double hi) { return x < lo ? lo : x > hi ? hi : x; }
inline double zFrac(double x) { return x - std::floor(x); }
inline double zPrinc(double x) { return x - TWO_PI * std::round(x / TWO_PI); }
inline int32_t imul(int32_t a, int32_t b) { return int32_t(uint32_t(a) * uint32_t(b)); }
// zHash(n): JS `n | 0` truncates toward zero (ToInt32)
inline int32_t toInt32(double d) { if (!std::isfinite(d)) return 0; double t = std::trunc(d); double m = std::fmod(t, 4294967296.0); if (m < 0) m += 4294967296.0; return int32_t(uint32_t(m)); }
inline double zHash(double n) {
    int32_t x = imul(toInt32(n), 374761393) + 668265263;
    x = imul(x ^ int32_t(uint32_t(x) >> 13), 1274126177); x ^= int32_t(uint32_t(x) >> 16);
    return double(uint32_t(x)) / 4294967296.0;
}
inline double zCurve(double t, double c) { return std::abs(c) < 1e-3 ? t : (std::exp(c * t) - 1) / (std::exp(c) - 1); }
struct ZRand { int32_t s; explicit ZRand(int32_t seed = 1) : s(seed ? seed : 1) {} double next() { s = imul(s, 1664525) + 1013904223; return double(uint32_t(s)) / 4294967296.0; } };

// fast sine table (4096 pts)
struct SinT { float t[4097]; SinT() { for (int i = 0; i <= 4096; i++) t[i] = float(std::sin(TWO_PI * i / 4096)); } };
inline const float* ZT() { static SinT s; return s.t; }
constexpr double ZTK = 4096 / TWO_PI, ZQ = PI / 2;
inline double zSin(double x) { const double f = x * ZTK, fi = std::floor(f), t = f - fi; const int j = int(int64_t(fi) & 4095); const float* T = ZT(); return T[j] + (T[j + 1] - T[j]) * t; }
inline double zCos(double x) { return zSin(x + ZQ); }
inline double zSinR(double ph) { return ZT()[int64_t(std::round(ph * 651.8986469)) & 4095]; }
inline double zCosR(double ph) { return ZT()[(int64_t(std::round(ph * 651.8986469)) + 1024) & 4095]; }
inline double zCubic(const float* x, int64_t len, double pos) {
    const double fi = std::floor(pos), t = pos - fi; const int64_t i = int64_t(fi);
    auto at = [&](int64_t k) -> double { return (k >= 0 && k < len) ? x[k] : 0.0; };
    const double xm = at(i - 1), x0 = at(i), x1 = at(i + 1), x2 = at(i + 2);
    const double c1 = 0.5 * (x1 - xm), c2 = xm - 2.5 * x0 + 2 * x1 - 0.5 * x2, c3 = 0.5 * (x2 - xm) + 1.5 * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}
inline double zTanh(double x) { if (x > 3) return 1; if (x < -3) return -1; const double x2 = x * x; return x * (27 + x2) / (27 + 9 * x2); }
inline double zKnee(double x) { const double a = std::abs(x); return a <= 0.9 ? x : (x < 0 ? -1 : 1) * (0.9 + 0.1 * std::tanh((a - 0.9) * 10)); }
inline float flush(float x) { return std::abs(x) < 1e-20f ? 0.f : x; }

// ---------------------------------------------------------------- radix-2 complex FFT (same as ZFFT)
class FFT {
public:
    explicit FFT(int n = 0) { if (n) init(n); }
    void init(int n_) {
        n = n_; int bits = 0; while ((1 << bits) < n) bits++;
        cs.resize(size_t(n / 2)); sn.resize(size_t(n / 2)); rev.resize(size_t(n));
        for (int i = 0; i < n / 2; i++) { cs[size_t(i)] = float(std::cos(TWO_PI * i / n)); sn[size_t(i)] = float(std::sin(TWO_PI * i / n)); }
        for (int i = 0; i < n; i++) { int r = 0, x = i; for (int b = 0; b < bits; b++) { r = (r << 1) | (x & 1); x >>= 1; } rev[size_t(i)] = r; }
    }
    void transform(float* re, float* im, bool inv) const {
        for (int i = 0; i < n; i++) { const int j = rev[size_t(i)]; if (j > i) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); } }
        for (int size = 2; size <= n; size <<= 1) {
            const int half = size >> 1, step = n / size;
            for (int i = 0; i < n; i += size)
                for (int j = i, k = 0; j < i + half; j++, k += step) {
                    // double temporaries, float storage: the same rounding as the JS engine (Float32Array + double math)
                    const double c = cs[size_t(k)], s = inv ? sn[size_t(k)] : -sn[size_t(k)]; const int l = j + half;
                    const double tr = double(re[l]) * c - double(im[l]) * s, ti = double(re[l]) * s + double(im[l]) * c;
                    re[l] = float(re[j] - tr); im[l] = float(im[j] - ti); re[j] = float(re[j] + tr); im[j] = float(im[j] + ti);
                }
        }
        if (inv) { const float g = 1.f / n; for (int i = 0; i < n; i++) { re[i] *= g; im[i] *= g; } }
    }
    int size() const { return n; }
private:
    int n = 0; std::vector<float> cs, sn; std::vector<int> rev;
};
inline std::vector<float> zHann(int n) { std::vector<float> w(static_cast<size_t>(n)); for (int i = 0; i < n; i++) w[size_t(i)] = float(0.5 - 0.5 * std::cos(TWO_PI * i / n)); return w; }

// ---------------------------------------------------------------- shape cards
struct Card { std::vector<float> cr, ci, m, ux, uy; double duty = 0; bool valid = false; };
inline Card cardFromCx(const std::vector<double>& cr, const std::vector<double>& ci, double duty = 0) {
    Card c; const int K = CARD_K; c.cr.assign(K + 1, 0); c.ci.assign(K + 1, 0); c.m.assign(K + 1, 0); c.ux.assign(K + 1, 0); c.uy.assign(K + 1, 0);
    for (int k = 1; k <= K; k++) {
        const double r = k < int(cr.size()) ? cr[size_t(k)] : 0, i = k < int(ci.size()) ? ci[size_t(k)] : 0;
        c.cr[size_t(k)] = float(r); c.ci[size_t(k)] = float(i); c.m[size_t(k)] = float(std::hypot(double(float(r)), double(float(i))));
        const double p = std::atan2(double(float(i)), double(float(r))); c.ux[size_t(k)] = float(std::cos(p)); c.uy[size_t(k)] = float(std::sin(p));
    }
    c.duty = duty; c.valid = true; return c;
}
template <class T> inline void pulseCx(double d, int K, T* cr, T* ci) { for (int k = 1; k <= K; k++) { const double th = TWO_PI * k * d, mm = 2 * PI * k; cr[k] = 4 * std::sin(th) / mm; ci[k] = -4 * (1 - std::cos(th)) / mm; } }

class CardBank {
public:
    CardBank() {
        const int K = CARD_K, M = 8192; FFT fft(M);
        auto tri = [](double t) { return t < 0.25 ? 4 * t : t < 0.75 ? 2 - 4 * t : 4 * t - 4; };
        auto saw = [](double t) { return t < 0.5 ? 2 * t : 2 * t - 2; };
        auto fromFn = [&](auto fn, double duty = 0) {
            std::vector<float> re(M), im(M, 0.f); for (int n = 0; n < M; n++) re[size_t(n)] = float(fn(double(n) / M));
            fft.transform(re.data(), im.data(), false);
            std::vector<double> cr(K + 1, 0), ci(K + 1, 0); for (int k = 1; k <= K; k++) { cr[size_t(k)] = float(2.0 * re[size_t(k)] / M); ci[size_t(k)] = float(2.0 * im[size_t(k)] / M); }
            return cardFromCx(cr, ci, duty);
        };
        auto fromMag = [&](auto f) { std::vector<double> cr(K + 1, 0), ci(K + 1, 0); for (int k = 1; k <= K; k++) { cr[size_t(k)] = 0; ci[size_t(k)] = -float(f(k)); } return cardFromCx(cr, ci); };
        cards["sine"] = fromFn([](double t) { return std::sin(TWO_PI * t); });
        cards["tri"] = fromFn(tri); cards["saw"] = fromFn(saw); cards["square"] = fromFn([](double t) { return t < 0.5 ? 1.0 : -1.0; }, 0.5);
        cards["halfsine"] = fromFn([](double t) { return std::max(0.0, std::sin(TWO_PI * t)) * 2 - 0.6366; });
        cards["parabola"] = fromFn([](double t) { return t < 0.5 ? 16 * t * (0.5 - t) : -16 * (t - 0.5) * (1 - t); });
        cards["trap"] = fromFn([&](double t) { return std::max(-1.0, std::min(1.0, tri(t) * 2)); });
        cards["stairs"] = fromFn([](double t) { return (std::floor(t * 5) / 4) * 2 - 1; });
        { std::vector<double> cr(K + 1, 0), ci(K + 1, 0); for (int k = 1; k <= K; k++) { const double a = std::pow(k, -0.5), ph = k <= 6 ? 0 : PI * (k - 6) * (k - 6) / 90; cr[size_t(k)] = float(a * std::cos(ph)); ci[size_t(k)] = float(a * std::sin(ph)); } cards["buzz"] = cardFromCx(cr, ci); }
        cards["dsaw"] = fromFn([&](double t) { return saw(t) + 0.6 * saw(std::fmod(2 * t, 1.0)); });
        cards["organ"] = fromMag([](int k) { switch (k) { case 1: return 1.0; case 2: return 0.8; case 3: return 0.6; case 4: return 0.5; case 5: return 0.25; case 6: return 0.18; case 8: return 0.35; default: return 0.0; } });
        cards["hollow"] = fromMag([](int k) { return k % 2 ? std::pow(k, -1.5) : 0.0; });
        cards["vocal"] = fromMag([](int k) { return (1.0 / k) * (0.4 + 2.2 * std::exp(-std::pow((k - 7) / 2.5, 2)) + 1.2 * std::exp(-std::pow((k - 16) / 4.0, 2))); });
        { std::vector<double> cr(K + 1, 0), ci(K + 1, 0); pulseCx(0.08, K, cr.data(), ci.data()); for (int k = 1; k <= K; k++) { cr[size_t(k)] = float(cr[size_t(k)]); ci[size_t(k)] = float(ci[size_t(k)]); } cards["pulse"] = cardFromCx(cr, ci, 0.08); }
    }
    // built-in cards, then the patch's saved / baked cards
    const Card& get(const std::string& id, const std::map<std::string, Card>* user = nullptr) const {
        auto it = cards.find(id); if (it != cards.end()) return it->second;
        if (user) { auto u = user->find(id); if (u != user->end()) return u->second; }
        return cards.at("sine");
    }
    static Card userCard(const std::vector<double>& m, const std::vector<double>& p) {
        const int K = CARD_K; std::vector<double> cr(K + 1, 0), ci(K + 1, 0);
        for (int k = 1; k <= K; k++) { const double a = k < int(m.size()) ? m[size_t(k)] : 0, ph = k < int(p.size()) ? p[size_t(k)] : 0; cr[size_t(k)] = float(a * std::cos(ph)); ci[size_t(k)] = float(a * std::sin(ph)); }
        return cardFromCx(cr, ci);
    }
    std::map<std::string, Card> cards;
};

// a shape line: which cards and how each gap blends
struct Line { std::vector<std::string> cards{"sine", "tri", "saw", "square", "pulse"}; std::vector<std::string> gaps{"spectral", "spectral", "spectral", "spectral"}; };

inline void zShapeCoefs(const CardBank& bank, const std::map<std::string, Card>* user, double pos, int K, float* cr, float* ci, const Line& L) {
    const int n = int(L.cards.size()), KK = std::min(K, CARD_K);
    for (int k = KK + 1; k <= K; k++) { cr[k] = 0; ci[k] = 0; }
    pos = clamp01(std::isfinite(pos) ? pos : 0);
    auto copy = [&](const Card& C) { for (int k = 1; k <= KK; k++) { cr[k] = C.cr[size_t(k)]; ci[k] = C.ci[size_t(k)]; } };
    if (n <= 1) { copy(bank.get(n ? L.cards[0] : "sine", user)); return; }
    const double x = pos * (n - 1); const int i = std::min(n - 2, int(std::floor(x))); const double t = x - i;
    const Card& A = bank.get(L.cards[size_t(i)], user); const Card& Bc = bank.get(L.cards[size_t(i + 1)], user);
    const std::string tr = size_t(i) < L.gaps.size() && !L.gaps[size_t(i)].empty() ? L.gaps[size_t(i)] : "spectral";
    if (t < 1e-6) { copy(A); return; } if (t > 1 - 1e-6) { copy(Bc); return; }
    if (tr == "step") { copy(t < 0.5 ? A : Bc); return; }
    if (tr == "spectral" && A.duty > 0 && Bc.duty > 0) { pulseCx(A.duty + (Bc.duty - A.duty) * t, KK, cr, ci); return; }
    if (tr == "blend") { for (int k = 1; k <= KK; k++) { cr[k] = float(A.cr[size_t(k)] + (Bc.cr[size_t(k)] - A.cr[size_t(k)]) * t); ci[k] = float(A.ci[size_t(k)] + (Bc.ci[size_t(k)] - A.ci[size_t(k)]) * t); } return; }
    const double lk = 1 / std::log(KK + 1.0); const bool wipe = tr == "wipe";
    for (int k = 1; k <= KK; k++) {
        double w = t; if (wipe) { const double r = std::log(double(k)) * lk, q = (t - (1 - r) * 0.65) / 0.35; w = q < 0 ? 0 : q > 1 ? 1 : q; }
        const double ma = A.m[size_t(k)], mb = Bc.m[size_t(k)], m = ma + (mb - ma) * w; double ux, uy;
        if (ma < 1e-7) { ux = Bc.ux[size_t(k)]; uy = Bc.uy[size_t(k)]; } else if (mb < 1e-7) { ux = A.ux[size_t(k)]; uy = A.uy[size_t(k)]; }
        else { ux = A.ux[size_t(k)] + (Bc.ux[size_t(k)] - A.ux[size_t(k)]) * w; uy = A.uy[size_t(k)] + (Bc.uy[size_t(k)] - A.uy[size_t(k)]) * w; const double l2 = ux * ux + uy * uy; if (l2 < 1e-6) { ux = -A.uy[size_t(k)]; uy = A.ux[size_t(k)]; } else { const double il = 1 / std::sqrt(l2); ux *= il; uy *= il; } }
        cr[k] = float(m * ux); ci[k] = float(m * uy);
    }
}

// ---------------------------------------------------------------- spectral warps (osc warp lanes)
enum Warp { W_NONE = 0, W_DRIVE, W_FOLD, W_ASYM, W_RECT, W_CRUSH, W_BEND, W_SYNC, W_SQUEEZE, W_MIRROR, W_TILT, W_ODDEVEN, W_FORMANT, W_SMEAR, W_STRETCH, W_COMB, W_DISPERSE };
inline bool isShaper(int w) { return w >= W_DRIVE && w <= W_CRUSH; }
inline bool isPhaseW(int w) { return w >= W_BEND && w <= W_MIRROR; }
inline bool isSpecW(int w) { return w >= W_TILT; }
inline void zSpecWarp(int t, double a, float* cr, float* ci, int K) {
    if (!isSpecW(t) || !(a >= 0)) return;
    double p0 = 0; for (int k = 1; k <= K; k++) p0 += cr[k] * cr[k] + ci[k] * ci[k];
    if (p0 < 1e-20) return;
    static thread_local float M[520], Nn[520], R[520], I[520];
    if (t == W_TILT) { const double e = (a - 0.5) * 2.6; if (std::abs(e) < 1e-3) return; for (int k = 2; k <= K; k++) { const double g = std::pow(e > 0 ? std::min(k, 48) : k, e); cr[k] *= g; ci[k] *= g; } }
    else if (t == W_ODDEVEN) { const double b = (a - 0.5) * 2; for (int k = 2; k <= K; k++) { const double g = (k & 1) ? (b > 0 ? 1 - b : 1) : (b < 0 ? 1 + b : 1); cr[k] *= g; ci[k] *= g; } }
    else if (t == W_COMB) { const double dep = std::min(1.0, a * 2.5), P = 2 + a * 5; for (int k = 2; k <= K; k++) { const double g = 1 - dep * (0.5 + 0.5 * std::cos(TWO_PI * (k - 1) / P)); cr[k] *= g; ci[k] *= g; } }
    else if (t == W_DISPERSE) { for (int k = 2; k <= K; k++) { const double th = a * 6 * PI * std::pow((k - 1) / 40.0, 2), c = zCosR(th), sn = zSinR(th), r = cr[k] * c - ci[k] * sn; ci[k] = cr[k] * sn + ci[k] * c; cr[k] = r; } }
    else if (t == W_FORMANT || t == W_SMEAR) {
        for (int k = 1; k <= K; k++) M[k] = std::hypot(cr[k], ci[k]);
        M[K + 1] = 0;
        if (t == W_FORMANT) { const double ff = std::pow(2, (a - 0.5) * 3); for (int k = 1; k <= K; k++) { const double x = k / ff; if (x <= 1) Nn[k] = M[1]; else { const int i = int(std::floor(x)); const double f = x - i; Nn[k] = i >= K ? 0 : M[i] + (M[i + 1] - M[i]) * f; } } }
        else { const double sg = a * 5 + 1e-3; const int Rr = int(std::ceil(sg * 3)); for (int k = 1; k <= K; k++) { double sm = 0, ws = 0; for (int j = std::max(1, k - Rr); j <= std::min(K, k + Rr); j++) { const double w = std::exp(-std::pow((j - k) / sg, 2) / 2); sm += M[j] * w; ws += w; } Nn[k] = sm / ws; } }
        for (int k = 1; k <= K; k++) { if (M[k] > 1e-9) { const double g = Nn[k] / M[k]; cr[k] *= g; ci[k] *= g; } else { cr[k] = 0; ci[k] = -Nn[k]; } }
        if (t == W_SMEAR) for (int k = 2; k <= K; k++) { const double th = a * PI * (zHash(k * 7.13) * 2 - 1), c = zCosR(th), sn = zSinR(th), r = cr[k] * c - ci[k] * sn; ci[k] = cr[k] * sn + ci[k] * c; cr[k] = r; }
    } else if (t == W_STRETCH) {
        std::fill(R, R + K + 2, 0.f); std::fill(I, I + K + 2, 0.f); R[1] = cr[1]; I[1] = ci[1];
        const double e = 1 + a * 0.6; for (int k = 2; k <= K; k++) { const int j = int(std::round(std::pow(k, e))); if (j <= K) { R[j] += cr[k]; I[j] += ci[k]; } }
        for (int k = 1; k <= K; k++) { cr[k] = R[k]; ci[k] = I[k]; }
    }
    double p1 = 0; for (int k = 1; k <= K; k++) p1 += cr[k] * cr[k] + ci[k] * ci[k];
    const double g = std::sqrt(p0 / std::max(1e-20, p1)); for (int k = 1; k <= K; k++) { cr[k] *= g; ci[k] *= g; }
}

// ---------------------------------------------------------------- cross synthesis on a harmonic table
enum XType { X_CROSS = 0, X_VOCODE, X_MAX, X_MEAN, X_SUM, X_DIFF, X_ILEAVE, X_XMORPH, X_RESIZE, X_FM, X_SYNC, X_RING, X_IMPOSE, X_CYCLES };
inline bool isXSpec(int t) { return t <= X_RESIZE; }
struct XSrc { const float* cr = nullptr; const float* ci = nullptr; int K = 0; double f = 0; };
inline void zSmooth(const float* src, float* dst, int n, int R) { for (int k = 1; k <= n; k++) { double s = 0, w = 0; for (int j = std::max(1, k - R); j <= std::min(n, k + R); j++) { const double q = R + 1 - std::abs(j - k); s += src[j] * q; w += q; } dst[k] = s / w; } }
inline void zCrossSpec(int t, double a, double b, float* cr, float* ci, int K, double fC, const XSrc& S) {
    if (!(S.K > 0) || !(a > 0.0005) || !isXSpec(t)) return;
    double pc = 0; for (int k = 1; k <= K; k++) pc += cr[k] * cr[k] + ci[k] * ci[k];
    if (pc < 1e-20) return;
    static thread_local float sm[524], Mm[524], C[524], D[524], E[524];
    const int SK = std::min(S.K, 512); double ps = 0;
    for (int j = 1; j <= SK; j++) { sm[j] = std::hypot(S.cr[j], S.ci[j]); ps += sm[j] * sm[j]; } sm[SK + 1] = 0;
    if (ps < 1e-20) return;
    const double gS = std::sqrt(pc / ps), ratio = fC / std::max(1.0, S.f);
    auto at = [&](const float* arr, double h) -> double { if (h < 1) return h > 0.5 ? arr[1] * (h - 0.5) * 2 : 0; if (h >= SK) return 0; const int i = int(h); const double f = h - i; return arr[i] + (arr[i + 1] - arr[i]) * f; };
    const double c1r = cr[1], c1i = ci[1];
    for (int k = 1; k <= K; k++) Mm[k] = std::hypot(cr[k], ci[k]);
    if (t == X_RESIZE) {
        for (int k = 1; k <= K; k++) { const double sr = k <= SK ? S.cr[k] * gS : 0, si = k <= SK ? S.ci[k] * gS : 0; cr[k] += (sr - cr[k]) * a; ci[k] += (si - ci[k]) * a; }
    } else if (t == X_XMORPH) {
        std::fill(C, C + K + 2, 0.f); std::fill(D, D + K + 2, 0.f);
        for (int j = 1; j <= K; j++) {
            const double ms = j <= SK ? sm[j] * gS : 0, mm = Mm[j] + (ms - Mm[j]) * a; if (mm < 1e-9) continue;
            const double pos = j + (j / ratio - j) * b, ux = Mm[j] > 1e-9 ? cr[j] / Mm[j] : 0, uy = Mm[j] > 1e-9 ? ci[j] / Mm[j] : -1; const int i = int(std::floor(pos)); const double f = pos - i;
            if (i >= 1 && i <= K) { C[i] += mm * (1 - f) * ux; D[i] += mm * (1 - f) * uy; }
            if (i + 1 >= 1 && i + 1 <= K) { C[i + 1] += mm * f * ux; D[i + 1] += mm * f * uy; }
        }
        for (int k = 1; k <= K; k++) { cr[k] = C[k]; ci[k] = D[k]; }
    } else {
        if (t == X_VOCODE) {
            const double sh = std::pow(2, (b - 0.5) * 2); zSmooth(Mm, C, K, 3); zSmooth(sm, D, SK, 2); D[SK + 1] = 0;
            for (int k = 1; k <= K; k++) E[k] = Mm[k] / std::max<double>(C[k], 1e-9) * at(D, k * ratio / sh) * gS;
        } else for (int k = 1; k <= K; k++) {
            const double sv = at(sm, k * ratio) * gS, m = Mm[k];
            E[k] = t == X_CROSS ? sv : t == X_MAX ? std::max<double>(m, sv) : t == X_MEAN ? (m + sv) * 0.5 : t == X_SUM ? m + sv : t == X_DIFF ? std::max<double>(0.0, m - sv) : ((k & 1) ? m : sv);
        }
        for (int k = 1; k <= K; k++) { const double m = Mm[k], tg = m + (E[k] - m) * a; if (m > 1e-9) { const double g = tg / m; cr[k] *= g; ci[k] *= g; } else { cr[k] = 0; ci[k] = -tg; } }
    }
    const double m1o = std::hypot(c1r, c1i), m1n = std::hypot(cr[1], ci[1]);
    if (m1o > 1e-9 && m1n < 0.3 * m1o) { if (m1n > 1e-12) { const double g = 0.3 * m1o / m1n; cr[1] *= g; ci[1] *= g; } else { cr[1] = c1r * 0.3; ci[1] = c1i * 0.3; } }
    double p1 = 0; for (int k = 1; k <= K; k++) p1 += cr[k] * cr[k] + ci[k] * ci[k];
    const double g = std::sqrt(pc / std::max(1e-20, p1)); for (int k = 1; k <= K; k++) { cr[k] *= g; ci[k] *= g; }
}

// random harmonic phases for resynthesis (ZPHASES)
struct Phases { double c[KMAX + 1], s[KMAX + 1]; Phases() { for (int k = 0; k <= KMAX; k++) { const double p = zHash(k * 7919 + 3) * TWO_PI; c[k] = std::cos(p); s[k] = std::sin(p); } } };
inline const Phases& ZPH() { static Phases p; return p; }

// ---------------------------------------------------------------- unison styles
inline const std::vector<double>* uniStyle(const std::string& s) {
    static const std::map<std::string, std::vector<double>> T = [] {
        auto h = [](double k) { return 12 * std::log2(k); };
        std::map<std::string, std::vector<double>> m;
        m["octaves"] = {0, 12, 24, -12, 36, 19, 31, 43}; m["power"] = {0, 7, 12, 19, 24, -12, 31, 36}; m["fifths"] = {0, 7, 14, 21, 28, 35, 42, 49}; m["fourths"] = {0, 5, 10, 15, 20, 25, 30, 35};
        m["harm"] = {h(1), h(2), h(3), h(4), h(5), h(6), h(7), h(8)}; m["odd"] = {h(1), h(3), h(5), h(7), h(9), h(11), h(13), h(15)};
        m["major"] = {0, 4, 7, 12, 16, 19, 24, 28}; m["minor"] = {0, 3, 7, 12, 15, 19, 24, 27}; m["sus2"] = {0, 2, 7, 12, 14, 19, 24, 26}; m["sus4"] = {0, 5, 7, 12, 17, 19, 24, 29};
        m["maj7"] = {0, 4, 7, 11, 12, 16, 19, 23}; m["min7"] = {0, 3, 7, 10, 12, 15, 19, 22}; m["dom7"] = {0, 4, 7, 10, 12, 16, 19, 22};
        return m;
    }();
    auto it = T.find(s); return it == T.end() ? nullptr : &it->second;
}
constexpr double UNI_ORDER[8] = {0, 1, -1, 0.5, -0.5, 0.75, -0.75, 0.25};

// ---------------------------------------------------------------- scales & tuning
struct Scale { bool on = false; int root = 0; bool steps[12] = {true, false, true, false, true, true, false, true, false, true, false, true}; bool any() const { for (bool b : steps) if (b) return true; return false; } };
inline bool zInScale(int n, const Scale& sc) { return sc.steps[(((n - sc.root) % 12) + 12) % 12]; }
inline int zSnapNote(double n, const Scale& sc) {
    static const bool MAJ[12] = {true, false, true, false, true, true, false, true, false, true, false, true};
    const bool any = sc.any(); auto ok = [&](int m) { return any ? sc.steps[(((m - sc.root) % 12) + 12) % 12] : MAJ[((m % 12) + 12) % 12]; };
    const int r = int(std::round(n)); if (ok(r)) return r;
    for (int d = 1; d < 12; d++) { const int a = r + d, b = r - d; const double da = std::abs(a - n), db = std::abs(b - n); if (ok(a) && ok(b)) return db <= da ? b : a; if (ok(a)) return a; if (ok(b)) return b; }
    return r;
}
inline int zDeg(int n, int k, const Scale& sc) { if (!sc.any()) return n + k; int x = n; const int d = k > 0 ? 1 : -1; for (int i = 0; i < std::abs(k); i++) { int g = 0; do { x += d; } while (!zInScale(x, sc) && ++g < 13); } return x; }
inline double zScaleBend(int n, double steps, const Scale& sc) { const int lo = int(std::floor(steps)); const double fr = steps - lo; const int a = zDeg(n, lo, sc), b = zDeg(n, lo + 1, sc); return a + (b - a) * fr - n; }
inline int zScaleSnap(int n, const Scale& sc) { if (!sc.on || !sc.any() || zInScale(n, sc)) return n; for (int d = 1; d < 12; d++) { if (zInScale(n + d, sc)) return n + d; if (zInScale(n - d, sc)) return n - d; } return n; }
struct Tuning { bool on = false; double base = 60; std::vector<double> cents; };
inline double zTuneMap(const Tuning& T, double n) { const int L = int(T.cents.size()); const double d = n - T.base; const double o = std::floor(d / L), g = d - o * L; return T.base + ((g == 0 ? 0 : T.cents[size_t(int(g) - 1)]) + o * T.cents[size_t(L - 1)]) / 100; }
inline double zTune(const Tuning& T, double p) { if (!T.on || T.cents.empty() || !(T.cents.back() > 0)) return p; const double n = std::floor(p), f = p - n, a = zTuneMap(T, n); return f > 1e-6 ? a + (zTuneMap(T, n + 1) - a) * f : a; }

// ---------------------------------------------------------------- knob space (mod routes)
enum Curve { C_LIN = 0, C_LOG, C_SQ };
struct Spec { double min = 0, max = 1, step = 0; int curve = C_LIN; };
inline double zToU(double v, const Spec& c) { const double lo = c.min, hi = c.max; return c.curve == C_LOG ? std::log(v / lo) / std::log(hi / lo) : c.curve == C_SQ ? ((v < 0 ? -1 : v > 0 ? 1 : 0) * std::sqrt(std::abs(v) / hi) + 1) / 2 : (v - lo) / (hi - lo); }
inline double zFromU(double u, const Spec& c) {
    u = clamp01(u); const double lo = c.min, hi = c.max; const double s = 2 * u - 1;
    double v = c.curve == C_LOG ? lo * std::pow(hi / lo, u) : c.curve == C_SQ ? (s < 0 ? -1 : s > 0 ? 1 : 0) * hi * s * s : lo + u * (hi - lo);
    if (c.step) v = std::round(v / c.step) * c.step; return v;
}
using Pts = std::vector<std::array<double, 3>>;
inline double zRc(const Pts& pts, double x) {
    if (pts.size() < 2) return x; if (x <= pts[0][0]) return pts[0][1];
    for (size_t i = 1; i < pts.size(); i++) if (x <= pts[i][0]) { const auto& a = pts[i - 1]; const auto& b = pts[i]; const double t = (x - a[0]) / std::max(1e-9, b[0] - a[0]); return a[1] + (b[1] - a[1]) * t; }
    return pts.back()[1];
}

// ---------------------------------------------------------------- LFO curve tables
struct LfoTab { float tab[1025]; double travel = 1; };
inline void zBuildLfo(Pts pts, LfoTab& out) {
    const int Nn = 1024; size_t j = 0;
    if (pts.size() < 2) pts = {{0, 0, 0}, {1, 1, 0}};
    for (int i = 0; i <= Nn; i++) {
        const double x = double(i) / Nn; while (j < pts.size() - 2 && x > pts[j + 1][0]) j++;
        const auto& a = pts[j]; const auto& b = pts[j + 1]; const double w = b[0] - a[0], t = w > 1e-9 ? clamp01((x - a[0]) / w) : 1;
        out.tab[i] = float(a[1] + (b[1] - a[1]) * zCurve(t, a[2]));
    }
    double tr = 0; for (int i = 1; i <= Nn; i++) tr += std::abs(double(out.tab[i]) - out.tab[i - 1]);
    out.travel = std::max(0.25, tr);
}

// ---------------------------------------------------------------- envelope (ZEnv)
struct EnvP { double dl = 0, a = 0.005, h = 0, d = 0.4, s = 0.8, r = 0.35, ac = 0, dc = -4, rc = -4; int retrig = -1; };
class ZEnv {
public:
    int st = 0; double v = 0, t = 0, tt = 0, rv = 0, v0 = 0, kv = 0; bool hr = false;
    void on(bool hr_) { st = 1; t = 0; tt = 0; hr = hr_; v0 = v; }
    void off() { if (st && st < 6) { st = 6; t = 0; rv = v; } }
    void kill() { if (st != 7 && st != 0) { st = 7; t = 0; kv = v; } else if (st == 0) v = 0; }
    void run(float* buf, int n, const EnvP& E, double sr) {
        const double dt = 1 / sr, dl = E.dl, a = std::max(0.0025, E.a), h = E.h, d = std::max(0.005, E.d), s = E.s, r = std::max(0.008, E.r);
        const double ca = E.ac, cd = E.dc, cr = E.rc, kT = 0.008;
        int S = st; double V = v, T = t;
        for (int i = 0; i < n; i++) {
            switch (S) {
                case 1: if (T >= dl) { S = 2; T = 0; } break;
                case 2: V = v0 + (1 - v0) * zCurve(std::min(1.0, T / a), ca); if (T >= a) { V = 1; S = 3; T = 0; } break;
                case 3: V = 1; if (T >= h) { T = 0; if (hr) { S = 6; rv = 1; } else S = 4; } break;
                case 4: V = 1 - (1 - s) * zCurve(std::min(1.0, T / d), cd); if (T >= d) { V = s; S = 5; } break;
                case 5: V = s; break;
                case 6: V = rv * (1 - zCurve(std::min(1.0, T / r), cr)); if (T >= r) { V = 0; S = 0; } break;
                case 7: { const double x = T / kT; if (x >= 1) { V = 0; S = 0; } else V = kv * (0.5 + 0.5 * std::cos(PI * x)); break; }
            }
            T += dt; tt += dt; if (buf) buf[i] = float(V);
        }
        st = S; v = V; t = T;
    }
    double monX(const EnvP& E) const { const double ads = E.dl + E.a + E.h + E.d; return st == 6 ? ads + t : st == 5 ? ads : std::min(tt, ads); }
};

// ---------------------------------------------------------------- waveshaper (ZShape)
class ZShape {
public:
    double ri = 1e-6, ro = 1e-6, prev = 0, dx = 0, dy = 0;
    void reset() { ri = 1e-6; ro = 1e-6; prev = 0; dx = 0; dy = 0; }
    void run(float* buf, int n, int type, double amt, double sr) {
        if (!isShaper(type) || !(amt > 0.001)) return;
        const double k = 1 - std::exp(-1 / (0.05 * sr)), wet = std::min(1.0, amt * 4);
        const double kd = 1 + amt * 14, kf = (1 + amt * 6) * PI * 0.5, ab = amt * 0.8, ak = 1 + amt * 6, ta = std::tanh(ab), q = std::pow(2, 8 - amt * 7);
        auto sh = [&](double x) {
            switch (type) {
                case W_DRIVE: return std::tanh(kd * x);
                case W_FOLD: return std::sin(x * kf);
                case W_ASYM: return std::tanh(ak * x + ab) - ta;
                case W_RECT: return (1 - amt) * x + amt * std::abs(x);
                default: return std::round(x * q) / q;
            }
        };
        for (int i = 0; i < n; i++) {
            const double x = buf[i];
            ri += (x * x - ri) * k;
            const double norm = 1 / (std::sqrt(ri) * 2.5 + 1e-5);
            const double y = 0.5 * (sh(0.5 * (prev + x) * norm) + sh(x * norm)); prev = x;
            const double yy = y - dx + 0.995 * dy; dx = y; dy = yy;
            ro += (yy * yy - ro) * k;
            const double g = std::min(8.0, std::sqrt(ri / (ro + 1e-12)));
            buf[i] = float(x + (yy * g - x) * wet);
        }
    }
};

// ---------------------------------------------------------------- noise source
class ZNoise {
public:
    uint32_t s = 7; double p0 = 0, p1 = 0, p2 = 0, p3 = 0, p4 = 0, p5 = 0, p6 = 0, b = 0, w1 = 0, lp = 0;
    explicit ZNoise(uint32_t seed = 7) : s(seed ? seed : 7) {}
    double white() { uint32_t x = s; x ^= x << 13; x ^= x >> 17; x ^= x << 5; s = x; return double(s) / 2147483648.0 - 1; }
    double next(int col) {
        const double w = white();
        if (col == 1) {
            p0 = 0.99886 * p0 + w * 0.0555179; p1 = 0.99332 * p1 + w * 0.0750759; p2 = 0.969 * p2 + w * 0.153852;
            p3 = 0.8665 * p3 + w * 0.3104856; p4 = 0.55 * p4 + w * 0.5329522; p5 = -0.7616 * p5 - w * 0.016898;
            const double o = p0 + p1 + p2 + p3 + p4 + p5 + p6 + w * 0.5362; p6 = w * 0.115926; return o * 0.085;
        }
        if (col == 2) { b = (b + 0.02 * w) / 1.02; return b * 2.6; }
        if (col == 3) { const double o = w - w1; w1 = w; return o * 0.36; }
        return w * 0.5;
    }
};
inline double zNoiseA(double tone, double sr) { const double fc = tone < 0 ? 20000 * std::pow(150.0 / 20000, -tone) : 20 * std::pow(8000.0 / 20, tone); return 1 - std::exp(-TWO_PI * std::min(fc, 0.45 * sr) / sr); }
struct NoiseG { double g[4][21]; double sr = 0; };
inline const NoiseG& noiseLevels(double sr) {
    static NoiseG G; if (G.sr == sr) return G;
    for (int c = 0; c < 4; c++) for (int t = 0; t <= 20; t++) {
        const double tone = t / 10.0 - 1, a = zNoiseA(tone, sr); ZNoise z(12345); double ss = 0; const int Nn = 16384;
        for (int i = 0; i < Nn + 2048; i++) { double x = z.next(c); if (tone < -0.02) { z.lp += (x - z.lp) * a; x = z.lp; } else if (tone > 0.02) { z.lp += (x - z.lp) * a; x -= z.lp; } if (i >= 2048) ss += x * x; }
        G.g[c][t] = std::min(12.0, 0.29 / std::sqrt(ss / Nn + 1e-12));
    }
    G.sr = sr; return G;
}

// ---------------------------------------------------------------- biquads (RBJ)
using Bq = std::array<double, 5>;
enum BqT { BQ_LP, BQ_HP, BQ_PEAK, BQ_LS, BQ_HS };
inline Bq zBq(int type, double f, double Q, double db, double sr) {
    f = std::min(0.45 * sr, std::max(10.0, f)); const double w = TWO_PI * f / sr, cs = std::cos(w), sn = std::sin(w), al = sn / (2 * Q), A = std::pow(10, db / 40);
    double b0, b1, b2, a0, a1, a2;
    switch (type) {
        case BQ_LP: b0 = (1 - cs) / 2; b1 = 1 - cs; b2 = b0; a0 = 1 + al; a1 = -2 * cs; a2 = 1 - al; break;
        case BQ_HP: b0 = (1 + cs) / 2; b1 = -(1 + cs); b2 = b0; a0 = 1 + al; a1 = -2 * cs; a2 = 1 - al; break;
        case BQ_PEAK: b0 = 1 + al * A; b1 = -2 * cs; b2 = 1 - al * A; a0 = 1 + al / A; a1 = -2 * cs; a2 = 1 - al / A; break;
        case BQ_LS: { const double s = 2 * std::sqrt(A) * al; b0 = A * ((A + 1) - (A - 1) * cs + s); b1 = 2 * A * ((A - 1) - (A + 1) * cs); b2 = A * ((A + 1) - (A - 1) * cs - s); a0 = (A + 1) + (A - 1) * cs + s; a1 = -2 * ((A - 1) + (A + 1) * cs); a2 = (A + 1) + (A - 1) * cs - s; break; }
        case BQ_HS: { const double s = 2 * std::sqrt(A) * al; b0 = A * ((A + 1) + (A - 1) * cs + s); b1 = -2 * A * ((A - 1) + (A + 1) * cs); b2 = A * ((A + 1) + (A - 1) * cs - s); a0 = (A + 1) - (A - 1) * cs + s; a1 = 2 * ((A - 1) - (A + 1) * cs); a2 = (A + 1) - (A - 1) * cs - s; break; }
        default: b0 = 1; b1 = b2 = a1 = a2 = 0; a0 = 1;
    }
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}
inline void zBqRun(const Bq* cs, int count, float* st, int o, float* X, int n) {
    for (int s = 0; s < count; s++) {
        const Bq& c = cs[s]; const int q = o + s * 2; double z1 = st[q], z2 = st[q + 1];
        for (int i = 0; i < n; i++) { const double x = X[i], y = c[0] * x + z1; z1 = c[1] * x - c[3] * y + z2; z2 = c[2] * x - c[4] * y; X[i] = float(y); }
        st[q] = float(z1); st[q + 1] = float(z2);
    }
}

} // namespace zc
