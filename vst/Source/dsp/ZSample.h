// Sampler: sample analysis (zorpAnalyze), raw cubic reader (ZRaw), transient grains (ZGrains), and the phase-locked
// spectral Glide reader with its morphs (ZGlide). Port of engine.js.
#pragma once
#include "ZParams.h"
#include <memory>

namespace zc {

struct Sample {
    bool mono = true; double sr = 44100; int len = 0, F = 0, lowBin = 0;
    std::vector<float> L, R, magL, magR, phM, dL, dR, omega, envT, envN, f0, bandPos;
    std::vector<int16_t> region; std::vector<double> onsets;
    const float* Rp() const { return mono ? L.data() : R.data(); }
    const float* mR() const { return mono ? magL.data() : magR.data(); }
};

inline std::shared_ptr<Sample> zorpAnalyze(std::vector<float> Lin, std::vector<float> Rin, double sr, double sens = 0.5) {
    auto S = std::make_shared<Sample>(); Sample& s = *S;
    const double onThr = 0.33 * std::pow(2, (0.5 - sens) * 2);
    s.mono = Rin.empty() || Rin == Lin; s.L = std::move(Lin); if (!s.mono) s.R = std::move(Rin);
    const float* L = s.L.data(); const float* R = s.Rp();
    const int len = int(s.L.size()), F = int(std::ceil(len / double(H))) + 2; s.len = len; s.F = F; s.sr = sr;
    FFT fft(N); const auto win = zHann(N); const size_t FB = size_t(F) * B;
    s.magL.assign(FB, 0); if (!s.mono) { s.magR.assign(FB, 0); s.dL.assign(FB, 0); s.dR.assign(FB, 0); }
    s.phM.assign(FB, 0); s.omega.assign(FB, 0); s.envT.assign(FB, 0); s.region.assign(FB, -1); s.envN.assign(size_t(F) * NB, 0); s.f0.assign(size_t(F), 0);
    std::vector<float> energy(static_cast<size_t>(F)), flux(static_cast<size_t>(F)), re(N), im(N), mavg(B), prevM(B, 0.f), prevPh(B, 0.f); std::vector<double> pre(B + 1);
    const double binHz = sr / N; int bandEdge[NB + 1]; double bandCenter[NB];
    for (int i = 0; i <= NB; i++) bandEdge[i] = std::min(B - 1, std::max(1, int(std::round(30 * std::pow((sr / 2) / 30, double(i) / NB) / binHz))));
    for (int b = 0; b < NB; b++) bandCenter[b] = 0.5 * (bandEdge[b] + bandEdge[b + 1]);
    s.bandPos.assign(B, 0);
    for (int k = 0; k < B; k++) {
        if (k <= bandCenter[0]) s.bandPos[size_t(k)] = 0; else if (k >= bandCenter[NB - 1]) s.bandPos[size_t(k)] = NB - 1;
        else { int b = 0; while (b < NB - 2 && bandCenter[b + 1] < k) b++; s.bandPos[size_t(k)] = float(b + (k - bandCenter[b]) / std::max(1e-6, bandCenter[b + 1] - bandCenter[b])); }
    }
    std::vector<int> peaks(B); double lastF0 = 200;
    for (int f = 0; f < F; f++) {
        const int c = f * H, s0 = c - N / 2; const size_t o = size_t(f) * B;
        for (int n = 0; n < N; n++) { const int idx = s0 + n; const bool ok = idx >= 0 && idx < len; re[size_t(n)] = ok ? L[idx] * win[size_t(n)] : 0.f; im[size_t(n)] = ok ? R[idx] * win[size_t(n)] : 0.f; }
        fft.transform(re.data(), im.data(), false);
        double fmax = 0, e = 0;
        for (int k = 0; k < B; k++) {
            const int kN = (N - k) % N; const double zr = re[size_t(k)], zi = im[size_t(k)], br = re[size_t(kN)], bi = -im[size_t(kN)];
            const double xlr = (zr + br) * 0.5, xli = (zi + bi) * 0.5, xrr = (zi - bi) * 0.5, xri = -(zr - br) * 0.5;
            double ml, mr, pm;
            if (s.mono) { ml = std::hypot(xlr, xli); mr = ml; pm = std::atan2(xli, xlr); s.magL[o + size_t(k)] = float(ml); }
            else { ml = std::hypot(xlr, xli); mr = std::hypot(xrr, xri); s.magL[o + size_t(k)] = float(ml); s.magR[o + size_t(k)] = float(mr); pm = std::atan2(xli + xri, xlr + xrr); s.dL[o + size_t(k)] = float(zPrinc(std::atan2(xli, xlr) - pm)); s.dR[o + size_t(k)] = float(zPrinc(std::atan2(xri, xrr) - pm)); }
            s.phM[o + size_t(k)] = float(pm);
            const double bc = TWO_PI * k / N;
            s.omega[o + size_t(k)] = float(f == 0 ? bc : bc + zPrinc(pm - prevPh[size_t(k)] - bc * H) / H);
            prevPh[size_t(k)] = float(pm);
            const double m = s.mono ? ml : 0.5 * (ml + mr); mavg[size_t(k)] = float(m); if (m > fmax) fmax = m; e += m * m;
        }
        energy[size_t(f)] = float(e);
        double fl = 0, tot = 0;
        for (int k = 1; k < B; k++) { const double w = std::sqrt(double(k)); const double d = mavg[size_t(k)] - prevM[size_t(k)]; if (d > 0) fl += d * w; tot += mavg[size_t(k)] * w; prevM[size_t(k)] = mavg[size_t(k)]; }
        flux[size_t(f)] = float(fl / (tot + 1e-9));
        pre[0] = 0; for (int k = 0; k < B; k++) pre[size_t(k + 1)] = pre[size_t(k)] + mavg[size_t(k)];
        int np = 0; const double floorAbs = std::max(fmax * 0.0032, 1e-6 * N);
        for (int k = 2; k < B - 2; k++) {
            const double m = mavg[size_t(k)];
            if (m > mavg[size_t(k - 1)] && m >= mavg[size_t(k + 1)] && m > mavg[size_t(k - 2)] && m >= mavg[size_t(k + 2)] && m > floorAbs) {
                const int a = std::max(0, k - 16), b = std::min(B, k + 17); const double mean = (pre[size_t(b)] - pre[size_t(a)]) / (b - a);
                const double dev = std::abs(s.omega[o + size_t(k)] - TWO_PI * k / N) * N / TWO_PI;
                if (m > 2.0 * mean && dev <= 1.0) peaks[size_t(np++)] = k;
            }
        }
        for (int i = 0; i < np; i++) {
            const int p = peaks[size_t(i)];
            int lb = i > 0 ? ((peaks[size_t(i - 1)] + p) >> 1) + 1 : p - 3; lb = std::max({lb, p - 3, 0});
            int rb = i < np - 1 ? ((p + peaks[size_t(i + 1)]) >> 1) : p + 3; rb = std::min({rb, p + 3, B - 1});
            for (int k = lb; k <= rb; k++) s.region[o + size_t(k)] = int16_t(p);
        }
        if (np > 0) {
            auto amp = [&](int p) { return std::max(1e-9, mavg[size_t(p)] * 4.0 / N); };
            const int p0 = peaks[0]; const double a0 = amp(p0);
            for (int k = 0; k < p0; k++) { const double r = double(k) / p0; s.envT[o + size_t(k)] = float(a0 * r * r); }
            for (int i = 0; i < np - 1; i++) { const int pa = peaks[size_t(i)], pb = peaks[size_t(i + 1)]; const double la = std::log(amp(pa)), lb2 = std::log(amp(pb)); for (int k = pa; k < pb; k++) s.envT[o + size_t(k)] = float(std::exp(la + (lb2 - la) * (k - pa) / (pb - pa))); }
            const int pl = peaks[size_t(np - 1)]; const double al = amp(pl);
            for (int k = pl; k < B; k++) { const double r = pl / double(std::max(k, 1)); s.envT[o + size_t(k)] = float(al * r * r * r * r); }
        }
        double est = 0;
        if (np >= 2) { std::vector<int> diffs; for (int i = 1; i < np && peaks[size_t(i)] * binHz < 2000; i++) diffs.push_back(peaks[size_t(i)] - peaks[size_t(i - 1)]); if (!diffs.empty()) { std::sort(diffs.begin(), diffs.end()); est = diffs[diffs.size() >> 1] * binHz; } }
        if (!est && np >= 1) est = peaks[0] * binHz;
        if (est) lastF0 = std::min(1000.0, std::max(50.0, est));
        s.f0[size_t(f)] = float(lastF0);
        for (int b = 0; b < NB; b++) {
            double sm = 0, mn = 1e30; int cnt = 0;
            for (int k = bandEdge[b]; k <= bandEdge[b + 1]; k++) { const double m = mavg[size_t(k)]; if (m < mn) mn = m; if (s.region[o + size_t(k)] < 0) { sm += m * m; cnt++; } }
            s.envN[size_t(f) * NB + size_t(b)] = float(cnt ? std::sqrt(sm / cnt) : mn * 0.5);
        }
    }
    double maxE = 0; for (int f = 0; f < F; f++) maxE = std::max(maxE, double(energy[size_t(f)]));
    int lastOn = -99;
    for (int f = 2; f < F - 2; f++) {
        const double fl = flux[size_t(f)];
        if (fl > onThr && fl >= flux[size_t(f - 1)] && fl > flux[size_t(f + 1)] && energy[size_t(f)] > maxE * 1e-4 && energy[size_t(f)] > energy[size_t(f - 2)] * 1.4 && f - lastOn >= 4) {
            const int c = f * H; int best = c - H; double bestRise = -1, prevE = -1;
            for (int s0 = c - N / 2; s0 < c + H / 2; s0 += 64) {
                double be = 0; for (int i = s0; i < s0 + 64; i++) if (i >= 0 && i < len) { const double v = L[i] + R[i]; be += v * v; }
                if (prevE >= 0 && be - prevE > bestRise) { bestRise = be - prevE; best = s0; }
                prevE = be;
            }
            s.onsets.push_back(std::max(0, best)); lastOn = f;
        }
    }
    s.lowBin = int(std::ceil(150 / binHz));
    return S;
}
using SampleLib = std::map<std::string, std::shared_ptr<const Sample>>;
inline void resolveSamples(Patch& p, const SampleLib& lib) { p.samples.assign(p.sampleNames.size(), nullptr); for (size_t i = 0; i < p.sampleNames.size(); i++) { auto it = lib.find(p.sampleNames[i]); if (it != lib.end()) p.samples[i] = it->second; } }
inline double zRemap(const Sample& s, double pos) {
    const auto& on = s.onsets; if (on.empty()) return pos;
    int lo = 0, hi = int(on.size()) - 1, idx = -1;
    while (lo <= hi) { const int m = (lo + hi) >> 1; if (on[size_t(m)] <= pos + H) { idx = m; lo = m + 1; } else hi = m - 1; }
    if (idx < 0) return pos;
    const double os = on[size_t(idx)];
    return (pos >= os - H && pos < os + 2 * H) ? os + 2 * H : pos;
}
inline double sAt(const float* x, int len, double i) { const int k = int(i); return (k >= 0 && k < len) ? x[k] : 0; }   // JS `x[i | 0] || 0`

struct Led { int smooth = 0, alias = 0, trans = 0, level = 0, voices = 0; };

class ZRaw {
public:
    bool init = false, aa = false; double last = 0, vel = 1, gpos = 0, gvel = 0, gg = 0, a1 = 0, a2 = 0, b1 = 0, b2 = 0, l = 0, r = 0;
    void reset() { init = false; gg = 0; a1 = a2 = b1 = b2 = 0; }
    void read(const Sample& s, double pos, bool jumped, double sr) {
        if (!init) { init = true; last = pos; jumped = false; }
        const double v = pos - last;
        if (jumped) { gpos = last + vel; gvel = vel; gg = 1; } else vel += (v - vel) * 0.02;
        double L = zCubic(s.L.data(), s.len, pos), R = s.mono ? L : zCubic(s.R.data(), s.len, pos);
        if (gg > 0) {
            const double gl = zCubic(s.L.data(), s.len, gpos), gr = s.mono ? gl : zCubic(s.R.data(), s.len, gpos);
            const double a = gg, wm = std::sin((1 - a) * PI / 2), wg = std::sin(a * PI / 2);
            L = L * wm + gl * wg; R = R * wm + gr * wg;
            gpos += gvel; gg -= 1 / (0.012 * sr); if (gg < 0) gg = 0;
        }
        const double av = std::abs(vel); aa = av > 1.05;
        if (aa) { const double fc = std::min(0.45, 0.45 / av) * sr, k = 1 - std::exp(-TWO_PI * fc / sr); a1 += (L - a1) * k; a2 += (a1 - a2) * k; L = a2; b1 += (R - b1) * k; b2 += (b1 - b2) * k; R = b2; }
        else { a1 = a2 = L; b1 = b2 = R; }
        last = pos; l = L; r = R;
    }
};

class ZGrains {
public:
    struct G { double p, t, gain; }; G g[8]; int ng = 0; double l = 0, r = 0;
    void reset() { ng = 0; }
    void add(double start, double delay, double gain) { if (ng < 8) g[ng++] = {start, -delay, gain}; }
    void tick(const Sample& s, double sr) {
        double L = 0, R = 0; const double fi = 0.001 * sr, ho = 0.015 * sr, fo = 0.055 * sr;
        for (int i = ng - 1; i >= 0; i--) {
            G& q = g[i];
            if (q.t >= 0) {
                const double t = q.t; double e = t < fi ? t / fi : t < ho ? 1 : 0.5 + 0.5 * std::cos(PI * (t - ho) / fo);
                e *= q.gain; const double idx = q.p + t;
                const double a = sAt(s.L.data(), s.len, idx), b = s.mono ? a : sAt(s.R.data(), s.len, idx);
                L += a * e; R += b * e;
                if (t > ho + fo) { for (int j = i; j < ng - 1; j++) g[j] = g[j + 1]; ng--; continue; }
            }
            q.t++;
        }
        l = L; r = R;
    }
    void fire(const Sample& s, double from, double to, double delay, double gain, Led* led, double sr) {
        if (s.onsets.empty() || to <= from) return;
        for (double os : s.onsets) if (os > from && os <= to) { add(os - 0.003 * sr, delay, gain); if (led) led->trans = 1; }
    }
};

inline void zPartNorm(float* L, float* R, int n, double p0, double p1) { if (p1 < 1e-20 || p0 < 1e-20) return; const float g = float(std::min(4.0, std::pow(p0 / p1, 0.35))); for (int k = 0; k < n; k++) { L[k] *= g; R[k] *= g; } }

struct GOp { int t = 0; double a = 0.5, b = 0.5; int smp = -1; bool x = false; int ring = 0; };   // morph (t = MO_*) or a spectral cross lane (x: t = X_*)
struct GCtx { double fN = 110, bpm = 120; const Scale* scale = nullptr; const std::vector<std::shared_ptr<const Sample>>* samples = nullptr; };

class ZGlide {
public:
    std::vector<float> xr[2], xre, xim, xm, xe, xe2, phOut, olaL, olaR, re, im, outL, outR, mL, mR, mO, fzL, fzR, fzO, acL, acR, tL, tR, tO, tW, pk;
    int xwL[2] = {0, 0}; ZRand rnd; ZRaw raw; ZGrains grains, swG;
    GOp ops[6]; int nops = 0; GCtx cx; bool hasCx = false; int seed;
    int idx = H; bool init = false, jumpFlag = false, stOn = false, fzInit = false, crossed = false; double lastS = 0, vel = 1, rawMix = 0, rawTarget = 0, dOff = 0, stT0 = 0, stStart = 0, stLen = 1, stRep = 2, arpPh = 0, tuneR = 1, acRef = 0, lastPs = -1, cAcc = 0, l = 0, r = 0;
    int64_t hc = 0; int swIdx = 0, onI = -1;
    struct Cl { double p, t, len, pan; }; Cl cloud[32]; int ncl = 0;
    double sr = 44100;
    explicit ZGlide(int seed_) : rnd(seed_), seed(seed_) {
        for (auto& x : xr) x.assign(N, 0); xre.assign(N, 0); xim.assign(N, 0); xm.assign(B, 0); xe.assign(B, 0); xe2.assign(B, 0);
        phOut.assign(B, 0); olaL.assign(N, 0); olaR.assign(N, 0); re.assign(N, 0); im.assign(N, 0); outL.assign(H, 0); outR.assign(H, 0);
        mL.assign(B, 0); mR.assign(B, 0); mO.assign(B, 0); fzL.assign(B, 0); fzR.assign(B, 0); fzO.assign(B, 0); acL.assign(B, 0); acR.assign(B, 0);
        tL.assign(B + 2, 0); tR.assign(B + 2, 0); tO.assign(B + 2, 0); tW.assign(B + 2, 0); pk.assign(B, 0);
        reset();
    }
    void reset() {
        idx = H; init = false; std::fill(olaL.begin(), olaL.end(), 0.f); std::fill(olaR.begin(), olaR.end(), 0.f); lastS = 0; vel = 1; jumpFlag = false; rawMix = 0; rawTarget = 0; raw.reset(); grains.reset();
        hc = 0; dOff = 0; stOn = false; stT0 = 0; stStart = 0; stLen = 1; stRep = 2; arpPh = 0; tuneR = 1; fzInit = false; std::fill(acL.begin(), acL.end(), 0.f); std::fill(acR.begin(), acR.end(), 0.f);
        acRef = 0; swG.reset(); swIdx = 0; lastPs = -1; onI = -1; crossed = false; ncl = 0; cAcc = 0;
    }
    void setOps(const GOp* o, int n, const GCtx* c) {
        nops = std::min(n, 6); for (int i = 0; i < nops; i++) ops[i] = o[i]; hasCx = c != nullptr; if (c) cx = *c;
        bool fz = false, ac = false; for (int i = 0; i < nops; i++) { if (!ops[i].x && ops[i].t == MO_FREEZE) fz = true; if (!ops[i].x && ops[i].t == MO_ACCU) ac = true; }
        if (!fz) fzInit = false; if (!ac && acL[1] != 0) { std::fill(acL.begin(), acL.end(), 0.f); std::fill(acR.begin(), acR.end(), 0.f); }
    }
    void feedX(int lane, const float* buf, int n) { auto& Rg = xr[lane]; int w = xwL[lane]; for (int i = 0; i < n; i++) { Rg[size_t(w)] = buf[i]; w = (w + 1) % N; } xwL[lane] = w; }
    void tick(const FFT& fft, const std::vector<float>& win, Led& led, const Sample& s, double posS, bool jumped) {
        if (jumped) jumpFlag = true;
        if (idx >= H) { hop(fft, win, led, s, posS); idx = 0; }
        double L = outL[size_t(idx)], R = outR[size_t(idx)]; idx++;
        rawMix += (rawTarget - rawMix) * (1 / (0.04 * sr));
        if (rawMix > 0.001) { raw.read(s, posS - (N / 2) * vel, jumped, sr); const double m = rawMix; L = L * (1 - m) + raw.l * m; R = R * (1 - m) + raw.r * m; }
        else raw.init = false;
        grains.tick(s, sr); L += grains.l; R += grains.r;
        if (nops) post(s, posS, L, R);
        l = L; r = R;
    }
private:
    const Sample* smp(int id) const { if (!hasCx || !cx.samples || id < 0 || id >= int(cx.samples->size())) return nullptr; return (*cx.samples)[size_t(id)].get(); }
    void post(const Sample& s, double posS, double& L, double& R) {
        const auto& on = s.onsets; const double tau = 0.025 * s.sr; double d = 1e9;
        if (!on.empty()) {
            if (onI < 0 || std::abs(posS - lastPs) > 4096) { int lo = 0, hi = int(on.size()) - 1, k = -1; while (lo <= hi) { const int m = (lo + hi) >> 1; if (on[size_t(m)] <= posS) { k = m; lo = m + 1; } else hi = m - 1; } onI = k; }
            else { while (onI + 1 < int(on.size()) && on[size_t(onI + 1)] <= posS) { onI++; crossed = true; } while (onI >= 0 && on[size_t(onI)] > posS) onI--; }
            if (onI >= 0) d = posS - on[size_t(onI)];
        }
        const bool cr = crossed && posS > lastPs; crossed = false; lastPs = posS;
        for (int q = 0; q < nops; q++) {
            const GOp& op = ops[q]; if (op.x) continue;
            if (op.t == MO_TSHAPE) { const double e = std::exp(-d / tau), g = std::min(3.0, std::max(0.0, (1 + (op.a - 0.5) * 3 * e) * (1 + (op.b - 0.5) * 1.6 * (1 - e)))); L *= g; R *= g; }
            else if (op.t == MO_TSWAP) {
                const Sample* t = smp(op.smp);
                if (t && !t->onsets.empty()) {
                    if (cr) { swG.add(std::max(0.0, t->onsets[size_t(swIdx) % t->onsets.size()] - 0.003 * t->sr), 0, op.a * 1.2); swIdx++; }
                    const double g = 1 - op.a * 0.85 * std::exp(-d / tau); swG.tick(*t, sr); L = L * g + swG.l; R = R * g + swG.r;
                }
            } else if (op.t == MO_GRAIN) {
                const double rate = 4 + op.a * op.a * 70; cAcc += rate / sr;
                while (cAcc >= 1) { cAcc -= 1; if (ncl < 32) { const double len = (0.04 + rnd.next() * 0.08) * s.sr; const double p = std::max(0.0, std::min(s.len - len - 2, posS + (rnd.next() * 2 - 1) * op.b * 0.3 * s.sr - len / 2)); const double pan = (rnd.next() * 2 - 1) * (0.2 + op.b * 0.6); cloud[ncl++] = {p, 0, len, pan}; } }
                double gl = 0, gr = 0;
                for (int i = ncl - 1; i >= 0; i--) {
                    Cl& c = cloud[i]; const double w = 0.5 - 0.5 * std::cos(TWO_PI * c.t / c.len), x = c.p + c.t; const int xi = int(x); const double f = x - xi;
                    const double a1 = sAt(s.L.data(), s.len, xi) + (sAt(s.L.data(), s.len, xi + 1) - sAt(s.L.data(), s.len, xi)) * f;
                    const double b1 = s.mono ? a1 : sAt(s.R.data(), s.len, xi) + (sAt(s.R.data(), s.len, xi + 1) - sAt(s.R.data(), s.len, xi)) * f;
                    gl += a1 * w * (1 - c.pan) * 0.7071 * 1.414; gr += b1 * w * (1 + c.pan) * 0.7071 * 1.414; c.t++;
                    if (c.t >= c.len) { for (int j = i; j < ncl - 1; j++) cloud[j] = cloud[j + 1]; ncl--; }
                }
                const double nrm = 1.5 / std::sqrt(std::max(1.0, rate * 0.08)), wet = std::min(1.0, op.a * 1.5);
                L = L * (1 - wet) + gl * nrm * wet; R = R * (1 - wet) + gr * nrm * wet;
            }
        }
    }
    double elastic(const Sample& s, double rp, double a) const {
        const auto& on = s.onsets; if (on.empty() || a < 0.001) return rp;
        int lo = 0, hi = int(on.size()) - 1, k = -1; while (lo <= hi) { const int m = (lo + hi) >> 1; if (on[size_t(m)] <= rp) { k = m; lo = m + 1; } else hi = m - 1; }
        const double o0 = k >= 0 ? on[size_t(k)] : 0, o1 = k + 1 < int(on.size()) ? on[size_t(k + 1)] : s.len, Ls = std::max(1.0, o1 - o0), u = clamp01((rp - o0) / Ls);
        return o0 + (1 - std::pow(1 - u, 1 + a * 3)) * Ls;
    }
    void hop(const FFT& fft, const std::vector<float>& win, Led& led, const Sample& s, double posS) {
        const int F = s.F;
        bool jump = !init || jumpFlag;
        const double vel0 = jump ? vel : (posS - lastS) / H;
        if (!jump) vel += (vel0 - vel) * 0.5;
        const bool slow = std::abs(vel) < 0.75;
        rawTarget = (!jump && nops == 0 && std::abs(vel0 - 1) < 0.015) ? 1 : 0;
        if (!jump && slow && vel0 > 0) grains.fire(s, lastS, posS, N / 2, 1, &led, sr);
        if (jump && init) led.smooth = 1;
        double rp = slow ? zRemap(s, posS) : posS, pe;
        if (nops) {
            for (int q = 0; q < nops; q++) if (!ops[q].x && ops[q].t == MO_ELASTIC) rp = elastic(s, rp, ops[q].a);
            pe = rp / H;
            for (int q = 0; q < nops; q++) {
                const GOp& op = ops[q]; if (op.x) continue;
                if (op.t == MO_STUTTER) {
                    static const double DV[4] = {0.125, 0.25, 0.5, 1}; const double bpm = hasCx && cx.bpm > 0 ? cx.bpm : 120;
                    const int64_t sl = std::max<int64_t>(1, int64_t(std::round(DV[int(std::round(op.b * 3))] * 60 / bpm * s.sr / H)));
                    if (!stOn && hc % sl == 0 && zHash(hc * 1.37 + seed) < op.a) { stOn = true; stStart = pe; stT0 = double(hc); stLen = double(sl); stRep = 2 + std::floor(zHash(hc * 3.1 + 7) * 3); }
                    if (stOn) { const double k = hc - stT0; if (k >= stLen * stRep) stOn = false; else { pe = stStart + std::fmod(k, stLen); if (k > 0 && std::fmod(k, stLen) == 0) jump = true; } }
                } else if (op.t == MO_DRUNK) { dOff += (rnd.next() - 0.5) * (0.5 + op.b * 4); const double Rr = op.a * 24; dOff = std::max(-Rr, std::min(Rr, dOff)); pe += dOff; }
                else if (op.t == MO_SHUFFLE) { const double Ls = 2 + std::round(op.b * 14), sg = std::floor(pe / Ls); if (zHash(sg * 7.7 + 1) < op.a) { const double grp = std::floor(sg / 4), pw = std::floor(zHash(grp * 13.1 + (int64_t(sg) & 3)) * 4); pe = (grp * 4 + pw) * Ls + (pe - sg * Ls); } }
                else if (op.t == MO_WEAVE) { const double Pw = 2 + std::round(op.b * 14), x = std::fmod(double(hc), 2 * Pw) / Pw, tri = x < 1 ? x : 2 - x; pe += op.a * 12 * (tri * 2 - 1); }
            }
        } else pe = rp / H;
        hc++;
        pe = std::min(F - 1.001, std::max(0.0, pe));
        const int f0 = int(std::floor(pe)); const double a = pe - f0; const int fn = a < 0.5 ? f0 : f0 + 1;
        const size_t o0 = size_t(f0) * B, o1 = o0 + B, on = size_t(fn) * B;
        float* ph = phOut.data(); const int16_t* reg = s.region.data(); const float* om = s.omega.data(); const float* pm = s.phM.data(); const int low = s.lowBin;
        float* WL = mL.data(); float* WR = mR.data(); float* WO = mO.data(); const float* sL = s.magL.data(); const float* sR = s.mR();
        for (int k = 0; k < B; k++) { WL[k] = float(sL[o0 + size_t(k)] + (sL[o1 + size_t(k)] - sL[o0 + size_t(k)]) * a); WR[k] = s.mono ? WL[k] : float(sR[o0 + size_t(k)] + (sR[o1 + size_t(k)] - sR[o0 + size_t(k)]) * a); WO[k] = float(om[o0 + size_t(k)] + (om[o1 + size_t(k)] - om[o0 + size_t(k)]) * a); }
        bool moved = false;
        if (nops) moved = spectral(s, f0, on, low);
        if (jump) { for (int k = 0; k < B; k++) ph[k] = pm[on + size_t(k)]; }
        else if (moved) { for (int k = 0; k < B; k++) { ph[k] = float(ph[k] + double(H) * WO[k]); if (ph[k] > 1e4f || ph[k] < -1e4f) ph[k] = float(zPrinc(ph[k])); } }
        else {
            for (int k = 0; k < B; k++) {
                const int r = reg[on + size_t(k)];
                if (r == k || (r < 0 && k < low)) { ph[k] = float(ph[k] + double(H) * WO[k]); if (ph[k] > 1e4f || ph[k] < -1e4f) ph[k] = float(zPrinc(ph[k])); }
                else if (r < 0) ph[k] = float(double(int(rnd.next() * 4096)) / ZTK);
            }
            for (int k = 0; k < B; k++) { const int r = reg[on + size_t(k)]; if (r >= 0 && r != k) ph[k] = float(double(ph[r]) + (double(pm[on + size_t(k)]) - pm[on + size_t(r)])); }
        }
        float* Re = re.data(); float* Im = im.data(); const float* dL = s.mono ? nullptr : s.dL.data(); const float* dR = s.mono ? nullptr : s.dR.data();
        for (int k = 0; k < B; k++) {
            const double ml = WL[k], mr = WR[k], pl = ph[k] + (dL ? dL[on + size_t(k)] : 0), pr = ph[k] + (dR ? dR[on + size_t(k)] : 0);
            double xlr, xli, xrr, xri; const double cl = zCos(pl), sl = zSin(pl);
            if (s.mono) { xlr = ml * cl; xli = ml * sl; xrr = xlr; xri = xli; } else { xlr = ml * cl; xli = ml * sl; xrr = mr * zCos(pr); xri = mr * zSin(pr); }
            if (k == 0 || k == B - 1) { xli = 0; xri = 0; }
            Re[k] = float(xlr - xri); Im[k] = float(xli + xrr);
            if (k > 0 && k < B - 1) { Re[N - k] = float(xlr + xri); Im[N - k] = float(-xli + xrr); }
        }
        fft.transform(Re, Im, true);
        const double sc = 1 / 1.5; float* oL = olaL.data(); float* oR = olaR.data();
        for (int n = 0; n < N; n++) { oL[n] = float(oL[n] + Re[n] * win[size_t(n)] * sc); oR[n] = float(oR[n] + Im[n] * win[size_t(n)] * sc); }
        std::copy(oL, oL + H, outL.begin()); std::copy(oR, oR + H, outR.begin());
        std::copy(oL + H, oL + N, oL); std::copy(oR + H, oR + N, oR); std::fill(oL + N - H, oL + N, 0.f); std::fill(oR + N - H, oR + N, 0.f);
        lastS = posS; jumpFlag = false; init = true;
    }
    void xspec(const GOp& op, float* WL, float* WR) {
        static FFT fftN(N); static const std::vector<float> WH = zHann(N / 2);
        const auto& Rg = xr[op.ring]; const int w0 = xwL[op.ring], Hn = N >> 1;
        for (int i = 0; i < N; i++) { xim[size_t(i)] = 0; xre[size_t(i)] = i < Hn ? Rg[size_t((w0 + Hn + i) % N)] * WH[size_t(i)] : 0.f; }
        fftN.transform(xre.data(), xim.data(), false);
        double ps = 0, pp = 0;
        for (int k = 0; k < B; k++) { xm[size_t(k)] = float(std::hypot(xre[size_t(k)], xim[size_t(k)])); ps += double(xm[size_t(k)]) * xm[size_t(k)]; const double m = (WL[k] + WR[k]) * 0.5; pp += m * m; }
        if (ps < 1e-14 || pp < 1e-14) return;
        const double g0 = std::sqrt(pp / ps), a = op.a, b = op.b; const int t = op.t;
        for (int k = 0; k < B; k++) xm[size_t(k)] = float(xm[size_t(k)] * g0);
        auto env = [&](std::vector<float>& E) { auto& cs = xre; cs[0] = 0; for (int k = 0; k < B; k++) cs[size_t(k + 1)] = cs[size_t(k)] + E[size_t(k)]; for (int k = 0; k < B; k++) { const int h = std::max(1, int(std::round(k * 0.07))), j0 = std::max(0, k - h), j1 = std::min(B - 1, k + h); E[size_t(k)] = float((cs[size_t(j1 + 1)] - cs[size_t(j0)]) / (j1 - j0 + 1) + 1e-9); } };
        if (t == X_VOCODE) { xe = xm; env(xe); for (int k = 0; k < B; k++) xe2[size_t(k)] = (WL[k] + WR[k]) * 0.5f; env(xe2); }
        const double sh = std::pow(2, (b - 0.5) * 2); double p0 = 0, p1 = 0;
        for (int k = 1; k < B; k++) {
            const double m = (WL[k] + WR[k]) * 0.5 + 1e-12, T = xm[size_t(k)]; p0 += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; double tg;
            if (t == X_CROSS || t == X_RESIZE) tg = T;
            else if (t == X_VOCODE) { const double ks = std::min(double(B - 1), k / sh); const int k0 = int(std::floor(ks)); const double f = ks - k0, es = xe[size_t(k0)] + (xe[size_t(std::min(B - 1, k0 + 1))] - xe[size_t(k0)]) * f; tg = m * es / xe2[size_t(k)]; }
            else if (t == X_MAX) tg = std::max(m, T); else if (t == X_MEAN) tg = (m + T) * 0.5; else if (t == X_SUM) tg = m + T; else if (t == X_DIFF) tg = std::max(0.0, m - T * 1.2);
            else if (t == X_ILEAVE) tg = (int(std::floor(std::log2(k + 1.0) * 3)) & 1) ? T : m;
            else if (t == X_XMORPH) tg = std::pow(m, 1 - b) * std::pow(T + 1e-12, b);
            else tg = m;
            const double g = std::min(30.0, std::pow(std::max(0.0, tg) / m, a)); WL[k] = float(WL[k] * g); WR[k] = float(WR[k] * g); p1 += double(WL[k]) * WL[k] + double(WR[k]) * WR[k];
        }
        zPartNorm(WL, WR, B, p0, p1);
    }
    bool spectral(const Sample& s, int f0, size_t on, int low) {
        float* WL = mL.data(); float* WR = mR.data(); float* WO = mO.data(); const int16_t* reg = s.region.data(); const double ssr = s.sr; bool moved = false;
        for (int q = 0; q < nops; q++) {
            const GOp& op = ops[q]; const double a = op.a, b = op.b;
            if (op.x) { xspec(op, WL, WR); continue; }
            switch (op.t) {
                case MO_FREEZE: {
                    if (!fzInit) { fzL = mL; fzR = mR; fzO = mO; fzInit = true; }
                    double pl = 0, ph2 = 0; for (int k = 0; k < B; k++) { pl += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; ph2 += double(fzL[size_t(k)]) * fzL[size_t(k)] + double(fzR[size_t(k)]) * fzR[size_t(k)]; }
                    const double r = pl > ph2 * 1.2 ? std::max(0.5 * (1 - b * 0.8), (1 - a) * (1 - a)) : (1 - a) * (1 - a) * (1 - 0.9 * b);
                    for (int k = 0; k < B; k++) { fzL[size_t(k)] = float(fzL[size_t(k)] + (WL[k] - fzL[size_t(k)]) * r); fzR[size_t(k)] = float(fzR[size_t(k)] + (WR[k] - fzR[size_t(k)]) * r); fzO[size_t(k)] = float(fzO[size_t(k)] + (WO[k] - fzO[size_t(k)]) * r); WL[k] = fzL[size_t(k)]; WR[k] = fzR[size_t(k)]; WO[k] = fzO[size_t(k)]; }
                    break;
                }
                case MO_BLUR: {
                    const int Rr = int(std::round(a * 12)); if (!Rr) break; const int F = s.F, i0 = std::max(0, f0 - Rr), i1 = std::min(F - 1, f0 + Rr), n = i1 - i0 + 1; const float* sL = s.magL.data(); const float* sR = s.mR();
                    for (int k = 0; k < B; k++) { double x = 0, y = 0; for (int f = i0; f <= i1; f++) { x += sL[size_t(f) * B + size_t(k)]; y += s.mono ? 0 : sR[size_t(f) * B + size_t(k)]; } WL[k] = float(x / n); WR[k] = s.mono ? WL[k] : float(y / n); }
                    break;
                }
                case MO_TRACE: {
                    int cnt = 0; for (int k = 0; k < B; k++) if (reg[on + size_t(k)] == k) pk[size_t(cnt++)] = WL[k] + WR[k];
                    const int keep = std::max(2, int(std::round(2 + 150 * (1 - a) * (1 - a))));
                    double thr = 0; if (cnt > keep) { std::vector<float> arr(pk.begin(), pk.begin() + cnt); std::nth_element(arr.begin(), arr.begin() + (keep - 1), arr.end(), std::greater<float>()); thr = arr[size_t(keep - 1)]; }
                    for (int k = 0; k < B; k++) { const int r = reg[on + size_t(k)]; const double g = r >= 0 ? ((WL[r] + WR[r]) >= thr ? 1 : 0) : 1 - a; if (g != 1) { WL[k] = float(WL[k] * g); WR[k] = float(WR[k] * g); } }
                    break;
                }
                case MO_ARP: {
                    arpPh += H / ssr * (0.1 + b * b * 6); const double x = std::fmod(arpPh, 2.0), tri = x < 1 ? x : 2 - x, lo = std::log2(80.0), hi = std::log2(8000.0), c = lo + (hi - lo) * tri;
                    double p0 = 0, p1 = 0; for (int k = 1; k < B; k++) { p0 += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; const double d = (std::log2(k * ssr / N) - c) / 0.6, g = 1 - a + a * 1.8 * std::exp(-d * d); WL[k] = float(WL[k] * g); WR[k] = float(WR[k] * g); p1 += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; }
                    zPartNorm(WL, WR, B, p0, p1); break;
                }
                case MO_ACCU: {
                    const double T = 0.1 + a * a * 8, d = std::exp(-H / (ssr * T)); double pl = 0, pa = 0;
                    for (int k = 0; k < B; k++) { pl += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; const double dk = std::pow(d, 1 + (1 - b) * 2 * k / B); acL[size_t(k)] = float(std::max<double>(WL[k], acL[size_t(k)] * dk)); acR[size_t(k)] = float(std::max<double>(WR[k], acR[size_t(k)] * dk)); pa += double(acL[size_t(k)]) * acL[size_t(k)] + double(acR[size_t(k)]) * acR[size_t(k)]; }
                    acRef = std::max(pl, acRef * std::exp(-H / ssr)); const double lim = acRef * 1.6, gq = pa > lim ? std::sqrt(lim / pa) : 1;
                    for (int k = 0; k < B; k++) { WL[k] = float(acL[size_t(k)] * gq); WR[k] = float(acR[size_t(k)] * gq); }
                    break;
                }
                case MO_EXAG: {
                    const double g = 1 + a * 2; double mx = 1e-12, p0 = 0; for (int k = 0; k < B; k++) { mx = std::max({mx, double(WL[k]), double(WR[k])}); p0 += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; }
                    double p1 = 0; for (int k = 0; k < B; k++) { WL[k] = float(std::pow(WL[k] / mx, g) * mx); WR[k] = float(std::pow(WR[k] / mx, g) * mx); p1 += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; }
                    const double nn = std::sqrt(p0 / std::max(1e-20, p1)); for (int k = 0; k < B; k++) { WL[k] = float(WL[k] * nn); WR[k] = float(WR[k] * nn); }
                    break;
                }
                case MO_LAYERS: {
                    const double gT = std::min(1.0, 2 * a), gN = std::min(1.0, 2 * (1 - a)); double p0 = 0, p1 = 0;
                    for (int k = 0; k < B; k++) { p0 += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; const int r = reg[on + size_t(k)]; const double g = (r >= 0 || k < low) ? gT : gN; WL[k] = float(WL[k] * g); WR[k] = float(WR[k] * g); p1 += double(WL[k]) * WL[k] + double(WR[k]) * WR[k]; }
                    zPartNorm(WL, WR, B, p0, p1); break;
                }
                case MO_SHIFT: case MO_STRETCH: case MO_LOCK: case MO_TUNE: movePartials(op, s, f0, on); moved = true; break;
                default: break;
            }
        }
        return moved;
    }
    void movePartials(const GOp& op, const Sample& s, int fi, size_t on) {
        float* WL = mL.data(); float* WR = mR.data(); float* WO = mO.data(); const int16_t* reg = s.region.data(); const double ssr = s.sr;
        std::fill(tL.begin(), tL.end(), 0.f); std::fill(tR.begin(), tR.end(), 0.f); std::fill(tO.begin(), tO.end(), 0.f); std::fill(tW.begin(), tW.end(), 0.f);
        const double fsrc = s.f0[size_t(fi)] > 50 ? s.f0[size_t(fi)] : 0, add = (op.a - 0.5) * 2 * 600, e = (op.a - 0.5) * 2 * 0.35, fref = fsrc ? fsrc : 110, fN = hasCx && cx.fN > 0 ? cx.fN : 110;
        if (op.t == MO_TUNE) {
            double tgt = 1; if (fsrc) { const double p = 69 + 12 * std::log2(fsrc / 440); static const Scale none; tgt = std::pow(2, (zSnapNote(p, hasCx && cx.scale ? *cx.scale : none) - p) * op.a / 12); }
            tuneR += (tgt - tuneR) * std::min(1.0, H / (ssr * (0.005 + op.b * 0.3)));
        }
        const double ratio = tuneR;
        for (int k = 0; k < B; k++) {
            const double ml = WL[k], mr = WR[k], m = ml + mr; if (m < 1e-12) continue;
            const int r = reg[on + size_t(k)], pkk = r >= 0 ? r : k; const double fp = std::max(1.0, WO[pkk] * ssr / TWO_PI), fq = std::max(0.0, WO[k] * ssr / TWO_PI);
            double fn;
            if (op.t == MO_SHIFT) fn = fq + add;
            else if (op.t == MO_STRETCH) fn = fq * (fref * std::pow(fp / fref, 1 + e)) / fp;
            else if (op.t == MO_LOCK) { const double h = std::max(1.0, std::round(fp / fN)); fn = fq * (fp + (h * fN - fp) * op.a) / fp; }
            else fn = fq * ratio;
            if (!(fn > 0) || fn >= ssr * 0.49) continue;
            const double t = fn * N / ssr; const int i = int(t); const double w = t - i, o2 = TWO_PI * fn / ssr;
            if (i < B) { tL[size_t(i)] = float(tL[size_t(i)] + ml * (1 - w)); tR[size_t(i)] = float(tR[size_t(i)] + mr * (1 - w)); tO[size_t(i)] = float(tO[size_t(i)] + o2 * m * (1 - w)); tW[size_t(i)] = float(tW[size_t(i)] + m * (1 - w)); }
            if (i + 1 < B) { tL[size_t(i + 1)] = float(tL[size_t(i + 1)] + ml * w); tR[size_t(i + 1)] = float(tR[size_t(i + 1)] + mr * w); tO[size_t(i + 1)] = float(tO[size_t(i + 1)] + o2 * m * w); tW[size_t(i + 1)] = float(tW[size_t(i + 1)] + m * w); }
        }
        for (int k = 0; k < B; k++) { WL[k] = tL[size_t(k)]; WR[k] = tR[size_t(k)]; WO[k] = tW[size_t(k)] > 1e-12f ? float(tO[size_t(k)] / tW[size_t(k)]) : float(TWO_PI * k / N); }
    }
};

} // namespace zc
