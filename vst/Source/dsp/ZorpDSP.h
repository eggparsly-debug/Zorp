// Zorp DSP core — C++ port of prototype/src/engine.js (milestone 1: the core voice path).
// No JUCE dependency: this header compiles on its own so it can be tested offline against the JS engine.
//
// Ported so far:   shape-card line oscillator (sine/tri/saw/square/pulse, spectral morph), sub, amp + mod envelopes,
//                  SVF / MS-20 / ladder / diode low-pass with the proto-18.5 guardrails, poly / mono / legato with
//                  same-note retrigger, glide, voice-steal fade, voice ring-down tail, DC block, look-ahead limiter
//                  with bass-safe hold, Bass Lock (phase reset + in-tune start).
// Not yet:         Pure sampler, cross synthesis, warps, unison, formant/comb filters, FX, mod matrix, LFOs, seq/arp.
#pragma once
#include <cmath>
#include <vector>
#include <array>
#include <algorithm>
#include <cstdint>
#include "ZJson.h"

namespace zorp {

constexpr double PI = 3.14159265358979323846, TWO_PI = 2.0 * PI;

// ---------------------------------------------------------------- small helpers
inline float curveT(float t, float c) { return std::abs(c) < 1e-3f ? t : (std::exp(c * t) - 1.f) / (std::exp(c) - 1.f); }
inline float knee(float x) { const float a = std::abs(x); return a <= 0.9f ? x : std::copysign(0.9f + 0.1f * std::tanh((a - 0.9f) * 10.f), x); }

// in-place radix-2 complex FFT (inverse when inv = true, unscaled)
inline void fft(std::vector<double>& re, std::vector<double>& im, bool inv) {
    const size_t n = re.size();
    for (size_t i = 1, j = 0; i < n; i++) { size_t bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); } }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = (inv ? 2 : -2) * PI / double(len), wr = std::cos(ang), wi = std::sin(ang);
        for (size_t i = 0; i < n; i += len) {
            double cr = 1, ci = 0;
            for (size_t k = 0; k < len / 2; k++) {
                const size_t a = i + k, b = a + len / 2;
                const double xr = re[b] * cr - im[b] * ci, xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr; im[b] = im[a] - xi; re[a] += xr; im[a] += xi;
                const double t = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = t;
            }
        }
    }
}

// ---------------------------------------------------------------- shape cards (harmonic spectra, cos/sin form)
constexpr int CARD_K = 256;
struct Card { std::array<float, CARD_K + 1> cr{}, ci{}, m{}, ux{}, uy{}; float duty = 0; };

class Cards {
public:
    // the default line: sine → tri → saw → square → pulse, spectral gaps (same as the prototype's ZLINE_DEF)
    std::array<Card, 5> line;
    Cards() {
        const int M = 4096;
        auto tri = [](double t) { return t < 0.25 ? 4 * t : t < 0.75 ? 2 - 4 * t : 4 * t - 4; };
        auto saw = [](double t) { return t < 0.5 ? 2 * t : 2 * t - 2; };
        auto fromFn = [&](auto fn, Card& c) {
            std::vector<double> re(M), im(M, 0.0); for (int n = 0; n < M; n++) re[n] = fn(n / double(M));
            fft(re, im, false);
            for (int k = 1; k <= CARD_K; k++) { c.cr[k] = float(2 * re[k] / M); c.ci[k] = float(2 * im[k] / M); }
        };
        fromFn([](double t) { return std::sin(TWO_PI * t); }, line[0]);
        fromFn(tri, line[1]);
        fromFn(saw, line[2]);
        fromFn([](double t) { return t < 0.5 ? 1.0 : -1.0; }, line[3]); line[3].duty = 0.5f;
        pulseCx(0.08f, line[4].cr.data(), line[4].ci.data()); line[4].duty = 0.08f;
        for (auto& c : line) finish(c);
    }
    static void pulseCx(float d, float* cr, float* ci) {
        for (int k = 1; k <= CARD_K; k++) { const double th = TWO_PI * k * d, mm = 2 * PI * k; cr[k] = float(4 * std::sin(th) / mm * 0.5); ci[k] = float(-4 * (1 - std::cos(th)) / mm * 0.5); }
    }
    static void finish(Card& c) {
        for (int k = 1; k <= CARD_K; k++) { c.m[k] = std::hypot(c.cr[k], c.ci[k]); const float p = std::atan2(c.ci[k], c.cr[k]); c.ux[k] = std::cos(p); c.uy[k] = std::sin(p); }
    }
    // a position along the line → harmonics 1..K (magnitude lerp + normalised phase-direction lerp, like zShapeCoefs)
    void shape(float pos, int K, float* cr, float* ci) const {
        K = std::min(K, CARD_K); pos = std::clamp(pos, 0.f, 1.f);
        const float x = pos * 4.f; const int i = std::min(3, int(x)); const float t = x - i;
        const Card& A = line[i]; const Card& B = line[i + 1];
        if (t < 1e-6f) { for (int k = 1; k <= K; k++) { cr[k] = A.cr[k]; ci[k] = A.ci[k]; } return; }
        if (A.duty > 0 && B.duty > 0) { pulseCx(A.duty + (B.duty - A.duty) * t, cr, ci); return; }
        for (int k = 1; k <= K; k++) {
            const float ma = A.m[k], mb = B.m[k], m = ma + (mb - ma) * t; float ux, uy;
            if (ma < 1e-7f) { ux = B.ux[k]; uy = B.uy[k]; } else if (mb < 1e-7f) { ux = A.ux[k]; uy = A.uy[k]; }
            else { ux = A.ux[k] + (B.ux[k] - A.ux[k]) * t; uy = A.uy[k] + (B.uy[k] - A.uy[k]) * t; const float l2 = ux * ux + uy * uy; if (l2 < 1e-6f) { ux = -A.uy[k]; uy = A.ux[k]; } else { const float il = 1.f / std::sqrt(l2); ux *= il; uy *= il; } }
            cr[k] = m * ux; ci[k] = m * uy;
        }
    }
};

// ---------------------------------------------------------------- band-limited wavetable oscillator
constexpr int TBL = 2048;
struct Table { std::vector<float> d = std::vector<float>(TBL + 1, 0.f); };

// one cycle with harmonics 1..K, RMS-normalised (level-matched across shapes, like the prototype)
inline void buildTable(const Cards& cards, float pos, int K, Table& out) {
    static thread_local std::vector<double> re(TBL), im(TBL);
    static thread_local std::array<float, CARD_K + 2> cr, ci;
    cards.shape(pos, K, cr.data(), ci.data());
    std::fill(re.begin(), re.end(), 0.0); std::fill(im.begin(), im.end(), 0.0);
    for (int k = 1; k <= K && k < TBL / 2; k++) { re[k] = cr[k]; im[k] = ci[k]; re[TBL - k] = cr[k]; im[TBL - k] = -ci[k]; }
    fft(re, im, true);
    double ss = 0; for (int i = 0; i < TBL; i++) ss += re[i] * re[i];
    const double g = 0.5 / std::sqrt(ss / TBL + 1e-12);   // RMS 0.5 → same loudness for every shape
    for (int i = 0; i < TBL; i++) out.d[i] = float(re[i] * 0.5 * g);
    out.d[TBL] = out.d[0];
}

// ---------------------------------------------------------------- envelope (port of ZEnv)
struct EnvParams { float dl = 0, a = 0.003f, h = 0, d = 0.4f, s = 0.85f, r = 0.12f, ac = 0, dc = -4, rc = -4; };
class Env {
public:
    int st = 0; float v = 0, t = 0, rv = 0, v0 = 0, kv = 0; bool hr = false;
    void on() { st = 1; t = 0; v0 = v; }
    void off() { if (st && st < 6) { st = 6; t = 0; rv = v; } }
    void kill() { if (st != 7 && st != 0) { st = 7; t = 0; kv = v; } else if (st == 0) v = 0; }   // 8 ms raised-cosine fade
    void run(float* buf, int n, const EnvParams& E, float sr) {
        const float dt = 1.f / sr, a = std::max(0.0025f, E.a), d = std::max(0.005f, E.d), r = std::max(0.008f, E.r), kT = 0.008f;
        for (int i = 0; i < n; i++) {
            switch (st) {
                case 1: if (t >= E.dl) { st = 2; t = 0; } break;
                case 2: v = v0 + (1 - v0) * curveT(std::min(1.f, t / a), E.ac); if (t >= a) { v = 1; st = 3; t = 0; } break;
                case 3: v = 1; if (t >= E.h) { t = 0; st = 4; } break;
                case 4: v = 1 - (1 - E.s) * curveT(std::min(1.f, t / d), E.dc); if (t >= d) { v = E.s; st = 5; } break;
                case 5: v = E.s; break;
                case 6: v = rv * (1 - curveT(std::min(1.f, t / r), E.rc)); if (t >= r) { v = 0; st = 0; } break;
                case 7: { const float x = t / kT; if (x >= 1) { v = 0; st = 0; } else v = kv * (0.5f + 0.5f * std::cos(float(PI) * x)); break; }
                default: break;
            }
            t += dt; buf[i] = v;
        }
    }
};

// ---------------------------------------------------------------- filters (SVF / MS-20 / ladder / diode, low-pass)
enum class FType { SVF = 0, Ladder, Diode, MS20 };
struct FilterParams { bool on = true; FType type = FType::Ladder; float cutoff = 2400, res = 0.15f, key = 1, drive = 0; };
class Filter {
public:
    float s[8] = {};   // per channel: [0..3] stages / integrators, [4] y4 feedback  (mono voice path)
    void reset() { std::fill(std::begin(s), std::end(s), 0.f); }
    void process(const FilterParams& F, float* X, int n, int note, float sr) {
        if (!F.on) return;
        const float fc = std::clamp(F.cutoff * std::pow(2.f, F.key * (note - 60) / 12.f), 15.f, 0.45f * sr);
        const float res = std::clamp(F.res, 0.f, 1.f), drive = std::clamp(F.drive, 0.f, 1.f), dg = 1 + drive * 6;
        const float g0 = std::tan(float(PI) * std::min(fc, 0.49f * sr) / sr);
        if (F.type == FType::SVF || F.type == FType::MS20) {
            // guardrail: resonance tapers above ~5 kHz (no piercing whistle)
            const bool ms = F.type == FType::MS20;
            const float hiT = 1 - 0.45f * std::clamp(std::log2(fc / 5000.f) / 2.f, 0.f, 1.f), rr = res * hiT, k = ms ? 2 - rr * 2.05f : 2 - rr * 1.98f;
            const float a1 = 1 / (1 + g0 * (g0 + k)), a2 = g0 * a1, a3 = g0 * a2;
            float ic1 = s[0], ic2 = s[1];
            for (int i = 0; i < n; i++) {
                float x = X[i] * dg; if (drive > 0) x = std::tanh(x) / std::min(dg, 1 + drive * 2.2f);
                const float v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
                ic1 = 2 * v1 - ic1; ic2 = 2 * v2 - ic2;
                if (ms) ic1 = std::clamp(ic1 - 0.1f * ic1 * ic1 * ic1, -1.6f, 1.6f); else { const float st = std::tanh(ic1); ic1 = st + (ic1 - st) * 0.75f; }
                X[i] = v2;
            }
            s[0] = flush(ic1); s[1] = flush(ic2);
        } else {
            // guardrail: the ladder's one-sample-late feedback rings harder as the cutoff rises → scale it back with the
            // cutoff, taper resonance above ~5 kHz, and give the passband back (bass clarity) up to res 0.5
            const bool diode = F.type == FType::Diode;
            const float fr = std::min(0.45f, fc / sr), hiT = 1 - 0.5f * std::clamp(std::log2(fc / 5000.f) / 2.f, 0.f, 1.f);
            const float kq = res * (diode ? 3.3f : 3.9f) * hiT / (1 + 6 * fr), comp = 1 + kq * 0.45f;
            const float lpK = (1 + kq * (1 - 0.45f * std::max(0.f, (res - 0.5f) / 0.5f))) / 0.9f / (comp * 1.1f);
            const float G = g0 / (1 + g0), dsc = drive > 0 ? std::min(dg, 1 + drive * 1.5f) : 1.f, off = diode ? std::tanh(0.15f) : 0.f;
            float s1 = s[0], s2 = s[1], s3 = s[2], s4 = s[3], y4p = s[4];
            for (int i = 0; i < n; i++) {
                const float fbv = diode ? std::tanh(kq * y4p + 0.15f) - off : std::tanh(kq * y4p);
                const float u = std::tanh(X[i] * dg * 0.9f - fbv);
                float v = (u - s1) * G; const float y1 = v + s1; s1 = y1 + v;
                v = (y1 - s2) * G; const float y2 = v + s2; s2 = y2 + v;
                v = (y2 - s3) * G; const float y3 = v + s3; s3 = y3 + v;
                v = (y3 - s4) * G; const float y4 = v + s4; s4 = y4 + v; y4p = y4;
                X[i] = (diode ? y3 : y4) * lpK * comp / dsc * 1.1f;
            }
            s[0] = flush(s1); s[1] = flush(s2); s[2] = flush(s3); s[3] = flush(s4); s[4] = flush(y4p);
        }
    }
private:
    static float flush(float x) { return std::abs(x) < 1e-20f ? 0.f : x; }
};

// ---------------------------------------------------------------- parameters for one block
enum class PlayMode { Poly = 0, Mono, Legato };
struct Params {
    float shape = 0, oscLevel = 0.85f; int oscOct = -1; float oscSemi = 0, oscFine = 0;
    float subLevel = 0; int subOct = 1; float subRound = 0;
    FilterParams filt;
    EnvParams amp, env2; float env2Amt = 0.2f;       // env2 → cutoff, in octaves × 4 (±1 = ±4 oct)
    PlayMode mode = PlayMode::Mono; int voices = 8; float glide = 0.035f, velAmp = 0.25f;
    float master = 0.8f; bool limiter = true, bassLock = true; float pbRange = 2;
};

// ---------------------------------------------------------------- one voice
class Voice {
public:
    bool active = false, released = false, dying = false; int note = 60, age = 0; float vel = 1, pitch = 60, target = 60;
    double ph = 0, subPh = 0; float tailT = 0;
    Env amp, env2; Filter filt; Table tab, tabOld; float tabPos = -1; int tabK = -1; float xf = 1;
    std::vector<float> eb, mb, buf;
    void prepare(int maxBlock) { eb.assign(maxBlock, 0); mb.assign(maxBlock, 0); buf.assign(maxBlock, 0); }
    void start(int n, float v, int a, float fromPitch, bool bassLock) {
        note = n; vel = v; age = a; active = true; released = false; dying = false; tailT = 0;
        target = float(n); pitch = fromPitch < 0 ? float(n) : fromPitch;
        amp.v = 0; amp.on(); env2.v = 0; env2.on(); filt.reset();
        if (bassLock) { ph = 0; subPh = 0; }   // Bass Lock: every note starts at the same phase (consistent, punchy low end)
    }
    void retrig(int n, float v, int a) { note = n; target = float(n); vel = v; age = a; released = false; amp.on(); env2.on(); }   // in place: no stacking, no click
};

// ---------------------------------------------------------------- the synth
class Engine {
public:
    Params P;
    void prepare(double sampleRate, int maxBlock) {
        sr = float(sampleRate); maxN = maxBlock; for (auto& v : voices) v.prepare(maxBlock);
        mix.assign(maxBlock, 0); laL.assign(64, 0); laW = 0; gCur = 1; gEnd = 1; gStep = 0; gHold = 0;
    }
    void noteOn(int note, float velocity) {
        const float vv = 1 - P.velAmp + P.velAmp * velocity;
        if (P.mode != PlayMode::Poly) {
            held.erase(std::remove(held.begin(), held.end(), note), held.end()); held.push_back(note);
            Voice* cur = nullptr; for (auto& v : voices) if (v.active && !v.dying) { cur = &v; break; }
            if (cur && (P.mode == PlayMode::Mono || !cur->released)) {
                const bool slide = P.glide > 0.0005f && (P.mode == PlayMode::Legato || !cur->released);
                if (P.mode == PlayMode::Legato && !cur->released) { cur->target = float(note); cur->note = note; }   // legato: glide, no retrigger
                else { cur->retrig(note, vv, ++age); if (!slide) cur->pitch = float(note); }
                if (!slide) cur->pitch = float(note);
                return;
            }
            Voice& v = freeVoice(); v.start(note, vv, ++age, lastPitch >= 0 && P.glide > 0.0005f && P.mode == PlayMode::Legato ? lastPitch : -1, P.bassLock); lastPitch = float(note); return;
        }
        // poly guardrail: the same note again while it still sounds retriggers that voice in place (no phase-aligned stacking)
        for (auto& v : voices) if (v.active && !v.dying && v.note == note) { v.retrig(note, vv, ++age); return; }
        int act = 0; for (auto& v : voices) if (v.active && !v.dying) act++;
        if (act >= std::max(1, P.voices)) {   // steal the oldest, released first, with the 8 ms fade
            Voice* old = nullptr; for (auto& v : voices) if (v.active && !v.dying && (!old || (v.released != old->released ? v.released : v.age < old->age))) old = &v;
            if (old) { old->amp.kill(); old->env2.kill(); old->dying = true; }
        }
        freeVoice().start(note, vv, ++age, -1, P.bassLock); lastPitch = float(note);
    }
    void noteOff(int note) {
        if (P.mode != PlayMode::Poly) {
            held.erase(std::remove(held.begin(), held.end(), note), held.end());
            for (auto& v : voices) if (v.active && !v.dying && v.note == note) {
                if (!held.empty()) { const int back = held.back(); if (P.mode == PlayMode::Legato) { v.target = float(back); v.note = back; } else v.retrig(back, v.vel, ++age); }
                else { v.released = true; v.amp.off(); v.env2.off(); }
            }
            return;
        }
        for (auto& v : voices) if (v.active && !v.released && v.note == note) { v.released = true; v.amp.off(); v.env2.off(); }
    }
    void allOff() { for (auto& v : voices) if (v.active) { v.amp.kill(); v.env2.kill(); v.dying = true; } held.clear(); }
    void pitchBend(float v) { pb = std::clamp(v, -1.f, 1.f); }

    // render n samples (mono engine → copied to both channels by the caller)
    void render(float* outL, float* outR, int n) {
        std::fill(mix.begin(), mix.begin() + n, 0.f);
        const float glideK = P.glide > 0.0005f ? 1 - std::exp(-1.f / (P.glide * sr) * n) : 1.f;
        for (auto& v : voices) {
            if (!v.active) continue;
            v.amp.run(v.eb.data(), n, P.amp, sr); v.env2.run(v.mb.data(), n, P.env2, sr);
            if (v.amp.st == 0) {   // guardrail: let the voice's filter ring out for 30 ms instead of cutting it off
                if (!P.filt.on || v.tailT > 0.03f * sr) { v.active = false; v.tailT = 0; continue; }
                v.tailT += n; v.dying = true;
            }
            v.pitch += (v.target - v.pitch) * glideK;
            const float semis = v.pitch + P.oscOct * 12 + P.oscSemi + P.oscFine / 100 + pb * P.pbRange;
            const float freq = 440.f * std::pow(2.f, (semis - 69) / 12.f);
            // harmonics that fit under Nyquist (with a little margin); rebuild the table when shape or band changes, crossfading
            const int K = std::clamp(int(0.45f * sr / std::max(1.f, freq)), 1, CARD_K);
            const float qp = std::round(P.shape * 512) / 512;
            if (qp != v.tabPos || K != v.tabK) { if (v.tabPos >= 0) { v.tabOld = v.tab; v.xf = 0; } buildTable(cards, qp, K, v.tab); v.tabPos = qp; v.tabK = K; }
            const double inc = freq / sr, subInc = inc / std::pow(2.0, P.subOct);
            float* b = v.buf.data();
            for (int i = 0; i < n; i++) {
                const double p = v.ph * TBL; const int i0 = int(p); const float fr = float(p - i0);
                float x = v.tab.d[i0] + (v.tab.d[i0 + 1] - v.tab.d[i0]) * fr;
                if (v.xf < 1) { const float y = v.tabOld.d[i0] + (v.tabOld.d[i0 + 1] - v.tabOld.d[i0]) * fr; x = y + (x - y) * v.xf; v.xf = std::min(1.f, v.xf + 1.f / 256); }
                v.ph += inc; if (v.ph >= 1) v.ph -= 1;
                const float sp = float(TWO_PI * v.subPh); const float sub = std::sin(sp) + P.subRound * 0.3f * std::sin(3 * sp);
                v.subPh += subInc; if (v.subPh >= 1) v.subPh -= 1;
                b[i] = (x * P.oscLevel + sub * P.subLevel * 0.5f) * v.eb[i] * v.vel;
            }
            FilterParams F = P.filt;
            const float em = v.mb[n - 1]; F.cutoff = std::clamp(F.cutoff * std::pow(2.f, P.env2Amt * 4 * em), 15.f, 0.45f * sr);
            v.filt.process(F, b, n, v.note, sr);
            for (int i = 0; i < n; i++) mix[i] += b[i];
        }
        // master: DC block, gain, look-ahead limiter with a bass-safe 45 ms hold
        const float rel = std::exp(-1.f / (0.08f * sr)); const int LA = 64, HOLD = int(0.045f * sr);
        for (int i = 0; i < n; i++) {
            float l = mix[i]; const float y = l - dcx + 0.9995f * dcy; dcx = l; dcy = y; l = y * P.master;
            if (P.limiter) {
                const float pk = std::abs(l), thr = 0.89f, want = pk > thr ? thr / pk : 1.f;
                if (want < gEnd || (want < gCur && gStep >= 0)) { gEnd = std::min(gEnd, want); const float st = (gEnd - gCur) / LA; if (st < gStep || gStep >= 0) gStep = st; }
                if (gStep < 0) { gCur += gStep; if (gCur <= gEnd) { gCur = gEnd; gStep = 0; gHold = HOLD; } }
                else if (gHold > 0) gHold--;
                else { gCur = 1 + (gCur - 1) * rel; gEnd = std::max(gEnd, gCur); }
                const float dl = laL[laW]; laL[laW] = l; laW = (laW + 1) % LA; l = knee(dl * gCur);
            }
            if (!std::isfinite(l)) l = 0;
            outL[i] = l; outR[i] = l;
        }
    }
    float limiterGain() const { return gCur; }
    int activeVoices() const { int c = 0; for (auto& v : voices) c += v.active; return c; }
private:
    Cards cards; std::array<Voice, 8> voices; std::vector<int> held; std::vector<float> mix, laL;
    float sr = 44100; int maxN = 512, age = 0, laW = 0, gHold = 0; float lastPitch = -1, pb = 0, dcx = 0, dcy = 0, gCur = 1, gEnd = 1, gStep = 0;
    Voice& freeVoice() { for (auto& v : voices) if (!v.active) return v; Voice* o = &voices[0]; for (auto& v : voices) if (v.age < o->age) o = &v; return *o; }
};

// ---------------------------------------------------------------- the page's patch tree → this engine's parameters
// (interim: the parts the C++ engine already has; the rest of the tree is kept and ignored until it is ported)
inline void paramsFromPatch(const JVal& P, Params& o) {
    const JVal& O = P["osc1"]; const bool on = O["on"].truthy(true);
    o.shape = std::clamp(O["ph"]["offset"].f(0), 0.f, 1.f); o.oscLevel = on ? O["level"].f(0.8f) : 0.f;
    o.oscOct = O["oct"].i(0); o.oscSemi = O["semi"].f(0); o.oscFine = O["fine"].f(0);
    const JVal& S = P["sub"]; o.subLevel = S["on"].truthy() ? S["level"].f(0.5f) : 0.f; o.subOct = std::clamp(S["oct"].i(1), 1, 2); o.subRound = S["round"].f(0);
    o.filt.on = false;
    for (int j = 1; j <= 6; j++) {
        const JVal& F = P[("f" + std::to_string(j)).c_str()]; if (!F["on"].truthy()) continue;
        const std::string t = F["type"].str("svf"); FType ft;
        if (t == "svf") ft = FType::SVF; else if (t == "ladder") ft = FType::Ladder; else if (t == "diode") ft = FType::Diode; else if (t == "ms20") ft = FType::MS20; else continue;
        o.filt.on = true; o.filt.type = ft; o.filt.cutoff = F["cutoff"].f(2000); o.filt.res = F["res"].f(0.2f); o.filt.key = F["key"].f(0); o.filt.drive = F["drive"].f(0);
        o.env2Amt = 0;
        for (auto& m : P["mods"].a) if (m["src"].str() == "env2" && m["path"].str() == "f" + std::to_string(j) + ".cutoff") o.env2Amt += m["amt"].f(0) * 2.5f;   // knob-space units → octaves/4 (log 20‥20k ≈ 10 oct)
        break;
    }
    auto env = [](const JVal& E, EnvParams& e) { e.dl = E["dl"].f(0); e.a = E["a"].f(0.005f); e.h = E["h"].f(0); e.d = E["d"].f(0.4f); e.s = E["s"].f(0.8f); e.r = E["r"].f(0.35f); e.ac = E["ac"].f(0); e.dc = E["dc"].f(-4); e.rc = E["rc"].f(-4); };
    env(P["env"], o.amp); env(P["env2"], o.env2);
    const JVal& Pl = P["play"]; const std::string md = Pl["mode"].str("poly");
    o.mode = md == "mono" ? PlayMode::Mono : md == "legato" ? PlayMode::Legato : PlayMode::Poly;
    o.voices = std::clamp(Pl["voices"].i(8), 1, 8); o.glide = Pl["glide"].f(0); o.velAmp = Pl["velAmp"].f(0.4f);
    o.master = P["master"].f(0.8f); o.pbRange = P["pbRange"].f(2);
    o.limiter = P["guard"]["limiter"].truthy(true); o.bassLock = P["guard"]["basslock"].truthy();
}

} // namespace zorp
