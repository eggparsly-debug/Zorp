// The Zorp processor (ZorpProcessor + ZVoice in engine.js), driven by the page's patch tree.
// Not yet ported: the sampler (osc SAMPLE mode, PURE). Those sources render silence until the sampler milestone.
#pragma once
#include "ZOsc.h"
#include "ZSample.h"
#include "ZFilter.h"
#include "ZFx.h"
#include <atomic>
#include <memory>

namespace zc {

// ---------------------------------------------------------------- playheads
struct PhState { double tot = 0, sm = 0, prevT = 0, ds = -1, du = 0, dsId = 0; bool init = false, done = false, hasId = false; };
inline double zPhVal(const Patch& pt, const Ph& p, double tot) {
    const double x = tot + p.offset;
    if (p.kind == 2) return zHash(std::floor(x) * 31 + 7);
    if (p.kind == 1) { const double nn = std::floor(x), f = x - nn, a = zHash(nn * 31 + 7), b = zHash(nn * 31 + 38); return a + (b - a) * (0.5 - 0.5 * std::cos(PI * f)); }
    if (p.tab < 0) return zFrac(x);
    const float* tb = pt.tabs[size_t(p.tab)].tab; const double f = zFrac(x) * 1024; const int i = int(f); const double t = f - i; return tb[i] + (tb[std::min(i + 1, 1024)] - tb[i]) * t;
}
inline double zPhCps(const Patch& pt, const Ph& p, double lenSec, double bpm) {
    if (p.rateMode == 1) return p.rate;
    if (p.rateMode == 2) return (bpm / 60) / (p.sync > 0 ? p.sync : 4) * (p.rate < 0 ? -1 : 1);
    const double region = std::max(1e-3, std::abs(p.end - p.start) * lenSec);
    const double travel = p.kind == 0 && p.tab >= 0 ? pt.tabs[size_t(p.tab)].travel : 1;
    return p.rate / (region * travel);
}
inline void zAdvance(const Patch& pt, PhState& st, const Ph& p, double cps, int n, double* pos, uint8_t* jmp, bool moving, bool smoothOn, double thr, double g, double sr) {
    const double inc = cps / sr;
    for (int i = 0; i < n; i++) {
        double tot = st.tot;
        if (p.once && std::abs(tot) >= 1) { tot = tot > 0 ? 0.999999 : -0.999999; st.done = true; }
        const double target = p.start + zPhVal(pt, p, tot) * (p.end - p.start); int j = 0;
        if (!st.init) { st.sm = target; st.init = true; j = 1; }
        else if (std::abs(target - st.prevT) > thr) { st.sm = target; j = 1; }
        else st.sm = smoothOn ? st.sm + (target - st.sm) * g : target;
        st.prevT = target; pos[i] = st.sm; jmp[i] = uint8_t(j);
        if (moving && !st.done) st.tot = tot + inc;
    }
}
inline void zDrive(PhState& st, const Ph& p, double val, int n, double* pos, uint8_t* jmp, bool smoothOn, double thr, double g) {
    const double target = p.start + clamp01(val) * (p.end - p.start), from = st.init ? st.prevT : target;
    for (int i = 0; i < n; i++) {
        const double t = from + (target - from) * (i + 1) / n; int j = 0;
        if (!st.init) { st.sm = t; st.init = true; j = 1; }
        else if (std::abs(t - st.prevT) > thr * 4) { st.sm = t; j = 1; }
        else st.sm = smoothOn ? st.sm + (t - st.sm) * g : t;
        st.prevT = t; pos[i] = st.sm; jmp[i] = uint8_t(j);
    }
}
inline double zChipPos(const Patch& pt, int chips, double x, double lo, double hi) {
    if (chips >= 0 && !pt.chips[size_t(chips)].empty()) {
        const auto& ch = pt.chips[size_t(chips)]; const std::pair<double, double>* best = nullptr; const std::pair<double, double>* low = &ch[0];
        for (const auto& c : ch) { if (c.first <= x && (!best || c.first > best->first)) best = &c; if (c.first < low->first) low = &c; }
        return (best ? best : low)->second;
    }
    return clamp01((x - lo) / (hi - lo));
}

// ---------------------------------------------------------------- one voice
struct XState { double lp = 0, last = 0, gap = 0, e = 0, pk = 1e-4, w = 0, rs = 1e-4, rx = 1e-4; int seg = 0, cnt = 0; void reset() { *this = XState(); } };
struct Voice {
    int id = 0; ZEnv env, hr; bool hrStarted = false;
    std::unique_ptr<ZTable> osc[2]; ZShape shp[2], shp2[2], shpR[2], shp2R[2];
    std::unique_ptr<ZTable> uni[2][7]; double ugp[2][8];
    float xprev[5][1024] = {};
    ZNoise nz, nz2; int nzSeed = 0; double nzT = 0; double sndU[8]; int nsndU = 0; double subHz = 55, pPos = 0;
    Params VPprev; bool hasVPprev = false; double stepPrev[5]; bool hasStepPrev[5] = {}; double stepSeen[5]; bool hasStepSeen[5] = {};
    double tailT = 0; XState xs[3][2][16];
    PhState ph[3]; ZEnv menv2, menv3, menvL[3]; PhState lfoE[2], lfo[3];
    double lv[5]; Vals vals; ZFilter fs[6]; ZDist dist;
    ZGlide glide; ZRaw raw; bool pureOn = false, pureKill = false; double pureGain = 0, pzl = 0, pzz = 0;
    struct PX { std::vector<float> L, R; int w = 0, rd = 0, rd0 = 0, per = 200, cnt = 0; double fade = 1, lp = 0, last = 0; } pxs[2];
    bool active = false, released = false, dying = false; int note = 60, age = 0; double vel = 1, subPh = 0, pitch = 60, target = 60, gFrom = 60, gT = 0, gDur = 0;
    int uniMade[2] = {0, 0};   // unison tables are made on first use (as in engine.js), which decides their starting phase
    static uint32_t nseed(int k) { const uint32_t s = uint32_t(zHash(k + 1000) * 4294967295.0); return s ? s : 7; }
    explicit Voice(int i) : id(i), nz(nseed(84 + 2 * i)), nz2(nseed(85 + 2 * i)), glide(i * 7 + 3) {
        for (auto& x : pxs) { x.L.assign(8192, 0.f); x.R.assign(8192, 0.f); }
        osc[0] = std::make_unique<ZTable>(i * 2 + 1); osc[1] = std::make_unique<ZTable>(i * 2 + 2);
        for (int k = 0; k < 2; k++) for (int u = 0; u < 7; u++) uni[k][u] = std::make_unique<ZTable>(i * 64 + (k ? 32 : 0) + u + 3);
        for (auto& a : ugp) std::fill(std::begin(a), std::end(a), -1.0);
        std::fill(std::begin(lv), std::end(lv), std::nan(""));
    }
    void prepare(double sr) { for (auto& f : fs) f.sr = sr; dist.sr = sr; dist.cyc.sr = sr; glide.sr = sr; }
    void restartMods() { for (auto& s : lfoE) s = PhState(); for (auto& s : lfo) s = PhState(); }
    void start(int n, double v, int a, double from, bool hasFrom, double gdur) {
        tailT = 0; note = n; target = n; pitch = hasFrom ? from : n; gFrom = pitch; gT = 0; gDur = (hasFrom && gdur > 0) ? gdur : 0;
        vel = v; age = a; active = true; released = false; hrStarted = false;
        env.v = 0; env.on(false); hr.st = 0; hr.v = 0;
        for (int k = 0; k < 2; k++) { shp[k].reset(); shp2[k].reset(); shpR[k].reset(); shp2R[k].reset(); }
        for (auto& a3 : xs) for (auto& a2 : a3) for (auto& x : a2) x.reset();
        for (auto& b : xprev) std::fill(std::begin(b), std::end(b), 0.f);
        for (int k = 0; k < 2; k++) { std::fill(std::begin(ugp[k]), std::end(ugp[k]), -1.0); for (int u = 0; u < uniMade[k]; u++) { uni[k][u]->reset(); uni[k][u]->phase = zHash(a * 13.7 + u * 7.3 + id); } }
        for (auto& p : ph) p = PhState();
        menv2.v = 0; menv2.on(false); menv3.v = 0; menv3.on(false); for (auto& e : menvL) { e.v = 0; e.on(false); } restartMods();
        std::fill(std::begin(lv), std::end(lv), std::nan(""));
        osc[0]->reset(); osc[1]->reset(); glide.reset(); for (auto& f : fs) f.reset(); dist.reset(); raw.reset(); subPh = 0; pureKill = false; pureGain = 0;
    }
    ZTable& uniTab(int k, int u) { while (uniMade[k] < u) uni[k][uniMade[k]++]->fresh(); return *uni[k][u - 1]; }
    void glideTo(int n, double dur) { gFrom = pitch; target = n; note = n; gT = 0; gDur = dur > 0 ? dur : 0; if (!gDur) pitch = n; }
    void retrig(int n, double v, int a, double gdur) {
        glideTo(n, gdur); vel = v; age = a; released = false; hrStarted = false; dying = false;
        env.on(false); hr.kill(); menv2.on(false); menv3.on(false); for (auto& e : menvL) e.on(false); restartMods();
        for (auto& p : ph) p = PhState();
        for (auto& f : fs) f.age = 0;
    }
    void release() { if (!released) { released = true; env.off(); menv2.off(); menv3.off(); for (auto& e : menvL) e.off(); hr.v = 0; hr.on(true); hrStarted = true; } }
    void kill() { env.kill(); hr.kill(); dying = true; }
};

// ---------------------------------------------------------------- status for the page (~30 Hz)
struct Status {
    int voices = 0; double load = 0, gr = 1;
    double meter[6] = {}; // osc1 osc2 pure sub noise out
    int led[5] = {};      // smooth alias trans level voices
    double comp[3][3] = {};
    double bass[3] = {-1, 0, 0};
    int nAct = 0;
    double phx[3][12] = {}; int nphx[3] = {}; double pos[3][12] = {}; int npos[3] = {};
    double env[12][3] = {};
    double live[NSRC] = {}; bool liveHas[NSRC] = {};
    double lfoPh[5][12] = {}; int nlfo[5] = {}; bool lfoOn[5] = {};
    double menv[5][12][3] = {}; int nmenv[5] = {}; bool menvOn[5] = {};
    double snd[12][10] = {}; int nsnd[12] = {};
};

// ---------------------------------------------------------------- the processor
class Engine {
public:
    static constexpr int NV = 12, MAXN = 1024;
    Engine() { for (int i = 0; i < NV; i++) voices.push_back(std::make_unique<Voice>(i)); fft.init(N); win = zHann(N); }

    void prepare(double sampleRate) {
        sr = sampleRate; for (auto& v : voices) v->prepare(sr);
        for (auto& f : gfs) f.sr = sr; gdist.sr = sr; gdist.cyc.sr = sr; gGlide.sr = sr;
        dly.prepare(sr); rev.prepare(sr); flg.sr = sr; comp.sr = sr; meq.sr = sr; noiseLevels(sr);
        laW = 0; std::fill(std::begin(laL), std::end(laL), 0.f); std::fill(std::begin(laR), std::end(laR), 0.f); gCur = gEnd = 1; gStep = 0; gHold = 0;
    }

    // patch handover (audio thread). The engine owns the Patch until it is retired; retired ones are collected by the caller.
    void setPatch(Patch* p) {
        if (!p) return;
        const uint64_t sig = structSig(p->P);
        bool anyActive = false; for (auto& v : voices) if (v->active) { anyActive = true; break; }
        if (pt && sig != curSig && anyActive) { if (pending) retire(pending); pending = p; pendingSig = sig; if (duckDir != -1 && duck > 0) duckDir = -1; if (duck <= 0) applyPending(); return; }
        if (pending) { retire(pending); pending = nullptr; }
        apply(p, sig);
    }
    // retired patches are freed by another thread (atomic slots: the audio thread never frees memory)
    Patch* takeRetired() { for (auto& r : retired) if (Patch* x = r.exchange(nullptr)) return x; return nullptr; }
    bool canTakePatch() const { int free = 0; for (auto& r : retired) if (!r.load()) free++; return free >= 3; }
    Patch* patchMut() { return pt; }
    const Patch* patch() const { return pt; }

    void setMw(double v) { mw = v; }
    void setPb(double v) { pb = std::max(-1.0, std::min(1.0, v)); }
    void panic() { for (auto& v : voices) v->active = false; nstack = 0; }
    void resetRun() { for (auto& g : gph) g = PhState(); for (auto& g : glfo) g = PhState(); for (auto& g : glfoE) g = PhState(); }

    void noteOn(int note, int vel127) {
        if (!pt) return; const Params& P = pt->P; const Play& PL = P.play;
        if (P.kbLock && P.scale.on) note = zScaleSnap(note, P.scale);
        const int mode = PL.mode; const double glide = PL.glide; const bool mono = mode != 0 || PL.voices <= 1;
        const double vc = P.velCurve, vv = std::pow(std::max(0.001, vel127 / 127.0), std::pow(2, -vc * 1.5));
        const bool heldBefore = nstack > 0;
        stackRemove(note); if (nstack < 128) stack[nstack++] = {note, vv};
        const double gl = (glide > 0 && (PL.glideMode != 1 || heldBefore)) ? glide : 0;
        auto f0of = [](int nn) { return 440 * std::pow(2, (nn - 69) / 12.0); };
        const bool sampleSrc = (P.osc1.on && P.osc1.mode == 1) || (P.osc2.on && P.osc2.mode == 1) || (P.pure.on && P.pure.ph.mode != PH_RUN);
        if (mono) {
            Voice* cur = nullptr; for (auto& v : voices) if (v->active && !v->dying && !v->released) { cur = v.get(); break; }
            const auto top = monoTarget(PL);
            if (cur && mode == 2) { if (top.n != cur->note) cur->glideTo(top.n, gl); lastPitch = top.n; hasLastPitch = true; return; }
            if (top.n != note) return;
            Voice* live[NV]; int nl = 0; for (auto& v : voices) if (v->active && !v->dying) live[nl++] = v.get();
            std::sort(live, live + nl, [](Voice* a, Voice* b) { return a->age > b->age; });
            if (!sampleSrc && nl) {
                Voice* keep = live[0]; for (int i = 1; i < nl; i++) live[i]->kill();
                keep->retrig(note, vv, ++age, gl);
                lastPitch = note; hasLastPitch = true; lastNote = note; lastF0 = f0of(note); return;
            }
            for (auto& v : voices) if (v->active && !v->dying) v->kill();
            const double from = cur ? cur->pitch : lastPitch; const bool hasFrom = gl && (cur || hasLastPitch);
            Voice& v = freeVoice(); v.dying = false; v.start(note, vv, ++age, from, hasFrom, gl); bassLockStart(v);
            lastPitch = note; hasLastPitch = true; lastNote = note; lastF0 = f0of(note); return;
        }
        {   // poly: the same note again retriggers in place
            Voice* same[NV]; int ns = 0; for (auto& v : voices) if (v->active && !v->dying && v->note == note) same[ns++] = v.get();
            if (ns) {
                if (!sampleSrc) { std::sort(same, same + ns, [](Voice* a, Voice* b) { return a->age > b->age; }); Voice* keep = same[0]; for (int i = 1; i < ns; i++) same[i]->kill(); keep->released = false; keep->retrig(note, vv, ++age, 0); lastPitch = note; hasLastPitch = true; lastNote = note; lastF0 = f0of(note); return; }
                for (int i = 0; i < ns; i++) same[i]->kill();
            }
        }
        int nf = 0; for (auto& F : P.f) if (F.on) nf++;
        const int nd = int(P.xcyc.on) + int(P.xdrv.on) + int(P.xcab.on);
        double rv = 0; for (int k = 0; k < 2; k++) { const Osc& c = P.osc(k); if (c.on) rv += std::ceil(std::min(eco ? 3.0 : 8.0, std::max(1.0, c.uni.voices)) - 1e-6) * (c.mode == 1 ? 2 : 1); }
        const int bud = 24, uniCap = rv > 3 ? std::max(1, int(std::floor(bud / rv))) : 8;
        const int pv = PL.voices > 0 ? int(PL.voices) : 8;
        const int cap = std::min({pv, uniCap, std::max(3, 8 - 2 * (int(P.osc1.on && P.osc1.mode == 1) + int(P.osc2.on && P.osc2.mode == 1)) - (nf + nd) / 3)});
        Voice* act[NV]; int na = 0; for (auto& v : voices) if (v->active && !v->dying) act[na++] = v.get();
        if (uniCap < std::min(pv, 8) && na >= uniCap) led[4] = 1;
        const int capL = loadF > 0.75 ? std::max(1, std::min(cap, na)) : cap;
        if (na >= capL) { std::sort(act, act + na, [](Voice* a, Voice* b) { return a->released == b->released ? a->age < b->age : a->released; }); act[0]->kill(); led[4] = 1; }
        Voice& v = freeVoice(); v.dying = false; v.start(note, vv, ++age, lastPitch, gl && hasLastPitch, gl); bassLockStart(v);
        lastPitch = note; hasLastPitch = true; lastNote = note; lastF0 = f0of(note);
        // guardrail: at most 4 per-voice pure-sample instances
        Voice* pp[NV]; int np = 0; for (auto& x : voices) if (x->active && x->pureOn && !x->pureKill && x.get() != &v) pp[np++] = x.get();
        if (np >= 4) { std::sort(pp, pp + np, [](Voice* a, Voice* b) { return a->age < b->age; }); pp[0]->pureKill = true; led[4] = 1; }
    }
    void noteOff(int note) {
        if (pt && pt->P.kbLock && pt->P.scale.on) note = zScaleSnap(note, pt->P.scale);
        const Play* PL = pt ? &pt->P.play : nullptr; const bool mono = PL && (PL->mode != 0 || PL->voices <= 1);
        stackRemove(note);
        if (mono) {
            Voice* cur = nullptr; for (auto& v : voices) if (v->active && !v->dying && !v->released) { cur = v.get(); break; }
            if (cur && nstack) { const auto top = monoTarget(*PL); if (top.n != cur->note) cur->glideTo(top.n, PL->glide); lastPitch = top.n; hasLastPitch = true; return; }
            if (cur) cur->release(); return;
        }
        for (auto& v : voices) if (v->active && v->note == note && !v->released) v->release();
    }
    int activeVoices() const { int c = 0; for (auto& v : voices) c += v->active; return c; }
    double limiterGain() const { return gCur; }
    double loadF = 0, load = 0;   // set by the host wrapper (CPU guard)
    void shed() {
        Voice* act[NV]; int na = 0; for (auto& v : voices) if (v->active && !v->dying) act[na++] = v.get(); if (na <= 1) return;
        std::sort(act, act + na, [](Voice* a, Voice* b) { return a->released == b->released ? a->age < b->age : a->released; }); act[0]->kill(); led[4] = 1;
    }

    // status snapshot (seqlock: written here, read by the editor)
    std::atomic<uint32_t> statusSeq{0}; Status status;
    bool readStatus(Status& out) const { const uint32_t a = statusSeq.load(std::memory_order_acquire); if (a & 1) return false; std::memcpy(&out, &status, sizeof(Status)); std::atomic_thread_fence(std::memory_order_acquire); return statusSeq.load(std::memory_order_relaxed) == a; }

    // ------------------------------------------------------------ render n ≤ 128 samples
    void render(float* OL, float* OR, int n) {
        if (pending && duck <= 0) applyPending();
        if (pending && duckDir != -1) duckDir = -1;
        if (!pt) { std::fill(OL, OL + n, 0.f); std::fill(OR, OR + n, 0.f); return; }
        const Patch& T = *pt; const Params& P0 = T.P;
        std::fill(mixL, mixL + n, 0.f); std::fill(mixR, mixR + n, 0.f);
        Vals gv; globalVals(T, P0, n, gv);
        zApplyMods(T, P0, gv, Pmod); const Params& P = Pmod; Pprev = Pmod; hasPprev = true;
        for (int s = 0; s < 3; s++) if (phOf(P, s).mode == PH_RUN) phaseFor(T, s, gph[s], n, gpos[s], gjmp[s], true, P, &gv);
        double gate = 0, hrGate = 0; Voice* newestV = nullptr;
        for (auto& vp : voices) {
            Voice& v = *vp; if (!v.active) continue;
            voiceVals(T, v, P0, n, gv);
            zApplyMods(T, P0, v.vals, v.VPprev); v.hasVPprev = true; const Params& VP = v.VPprev;
            if (!newestV || v.age >= newestV->age) newestV = &v;
            const EnvP& E = VP.env; const double velS = VP.play.velAmp;
            v.env.run(envB, n, E, sr); v.hr.run(hrB, n, E, sr);
            const double vg = (1 - velS) + velS * v.vel;
            const bool anyHR = (P.osc1.on && P.osc1.trig == 1) || (P.osc2.on && P.osc2.trig == 1) || (P.pure.on && P.pure.trig == 1);
            if (v.env.st == 0 && (!anyHR || v.dying || (v.hrStarted && v.hr.st == 0))) {
                bool ring = ZDist::active(VP); for (auto& F : VP.f) ring = ring || F.on;
                if (!ring || v.tailT > 0.03 * sr) { v.active = false; v.tailT = 0; continue; }
                v.tailT += n; v.dying = true;
            } else v.tailT = 0;
            gate = std::max(gate, envB[n - 1] * vg); hrGate = std::max(hrGate, hrB[n - 1] * vg);
            if (v.gDur > 0 && v.gT < 1) { v.gT = std::min(1.0, v.gT + n / (sr * v.gDur)); v.pitch = v.gFrom + (v.target - v.gFrom) * zCurve(v.gT, -VP.play.slope * 6); } else v.pitch = v.target;
            const double pbr = VP.pbRange, pbs = (VP.pbScale && VP.scale.on) ? zScaleBend(int(v.target), pbS * pbr, VP.scale) : pbS * pbr;
            const double baseHz = 440 * std::pow(2, (zTune(T.tuning, v.pitch) + pbs - 69) / 12);
            int srcs[6]; int ns = 0;
            for (int k = 0; k < 5; k++) { std::fill(sL[k], sL[k] + n, 0.f); std::fill(sR[k], sR[k] + n, 0.f); }
            bool done[5] = {};
            // sub and noise first: they can feed this block's cross lanes
            if (VP.sub.on && VP.sub.level >= 0) {
                const Osc& c1 = VP.osc1; const double f = baseHz * std::pow(2, c1.oct + c1.semi / 12 - (VP.sub.oct > 0 ? VP.sub.oct : 1)), inc = f / sr, lvl = VP.sub.level * vg * 0.5, rd = VP.sub.round;
                const double lp = std::isnan(v.lv[3]) ? lvl : v.lv[3]; v.lv[3] = lvl; float* xb = xbuf[3]; float* xp = v.xprev[3]; v.subHz = f;
                for (int i = 0; i < n; i++) { v.subPh += inc; if (v.subPh >= 1) v.subPh -= 1; const double ph = TWO_PI * v.subPh; xb[i] = xp[i] = float(std::sin(ph) + rd * 0.3 * std::sin(3 * ph)); }
                done[3] = true;
                if (!VP.sub.srcOnly) { srcs[ns++] = 3; for (int i = 0; i < n; i++) { const float x = float(xb[i] * envB[i] * (lp + (lvl - lp) * (i + 1) / n)); sL[3][i] += x; sR[3][i] += x; } }
            }
            if (VP.noise.on && (VP.noise.level > 0 || VP.noise.srcOnly)) {
                const Noise& Nz = VP.noise; const int col = Nz.color; const double tone = std::max(-1.0, std::min(1.0, Nz.tone)); float* xb = xbuf[4]; float* xp = v.xprev[4];
                double tone2 = tone;
                if (Nz.track) { const double fc0 = tone < 0 ? 20000 * std::pow(150.0 / 20000, -tone) : 20 * std::pow(400.0, tone), fc = std::min(20000.0, std::max(20.0, fc0 * std::pow(2, (v.pitch - 60) / 12 * Nz.track))); tone2 = tone < 0 ? -std::log(fc / 20000) / std::log(150.0 / 20000) : std::log(fc / 20) / std::log(400.0); tone2 = std::max(-1.0, std::min(1.0, tone2)); }
                const double a = zNoiseA(tone2, sr), tg = (tone2 + 1) * 10; const int ti = std::min(19, int(std::floor(tg))); const double tf = tg - ti; const auto& G = noiseLevels(sr).g[col]; const double cmp = G[ti] + (G[ti + 1] - G[ti]) * tf;
                const double wd = clamp01(Nz.width) * PI / 2, cw = std::cos(wd), sw = std::sin(wd);
                for (int i = 0; i < n; i++) {
                    double x1 = v.nz.next(col), x2 = v.nz2.next(col);
                    if (tone < -0.02) { v.nz.lp += (x1 - v.nz.lp) * a; v.nz2.lp += (x2 - v.nz2.lp) * a; x1 = v.nz.lp; x2 = v.nz2.lp; }
                    else if (tone > 0.02) { v.nz.lp += (x1 - v.nz.lp) * a; v.nz2.lp += (x2 - v.nz2.lp) * a; x1 -= v.nz.lp; x2 -= v.nz2.lp; }
                    xb[i] = xp[i] = float(x1 * cmp); nzR[i] = float((x1 * cw + x2 * sw) * cmp);
                }
                done[4] = true;
                if (!Nz.srcOnly) {
                    const float* gb = Nz.trig == 1 ? hrB : envB; const double lvl = Nz.level * vg, lp = std::isnan(v.lv[4]) ? lvl : v.lv[4]; v.lv[4] = lvl; srcs[ns++] = 4;
                    for (int i = 0; i < n; i++) { const double e = gb[i] * (lp + (lvl - lp) * (i + 1) / n); sL[4][i] += float(xb[i] * e); sR[4][i] += float(nzR[i] * e); }
                }
            }
            v.nsndU = 0;
            int order[2]; crossOrder(VP, order);
            for (int oi = 0; oi < 2; oi++) {
                const int s = order[oi]; const Osc& c = VP.osc(s); if (!c.on) continue;
                double* pos = vpos[s]; uint8_t* jmp = vjmp[s];
                if (c.ph.mode == PH_RUN) { pos = gpos[s]; jmp = gjmp[s]; }
                else phaseFor(T, s, v.ph[s], n, pos, jmp, c.ph.mode == PH_TRIG || v.released, VP, &v.vals);
                const double freq = baseHz * std::pow(2, oscSemis(VP, P0, s, v.pitch) / 12);
                ZTable& osc = *v.osc[s]; const int M = uniPlan(VP, s, v, freq);
                const int npost = crossPrep(T, VP, s, v, freq, baseHz, done, n);
                const Line& line = T.lines[size_t(c.line)]; const uint64_t lh = fnvs(1469598103934665603ULL, T.lineKey[s]);
                if (M > 1 && c.uni.style != 0 && !c.srcOnly) { for (int u = 1; u < M; u++) if (uGn[u] > 0.05 && std::abs(uSt[u]) > 0.3 && v.nsndU < 8) v.sndU[v.nsndU++] = uSt[u]; }
                if (M > 1) {
                    std::fill(uL, uL + n, 0.f); std::fill(uR, uR + n, 0.f); double* prev = v.ugp[s]; const double pan0 = c.pan;
                    double hi = 0; for (int u = 1; u < M; u++) if (std::abs(uSt[u]) <= 1.01 && uSt[u] > hi) hi = uSt[u];
                    for (int u = 0; u < M; u++) {
                        const double g1 = uGn[u], g0 = prev[u] < 0 ? g1 : prev[u]; prev[u] = g1; if (u > 0 && g0 <= 0 && g1 <= 0) continue;
                        ZTable& t = u == 0 ? osc : v.uniTab(s, u); const double fu = std::min(freq * std::pow(2, uSt[u] / 12), sr * 0.45); const bool near = u > 0 && std::abs(uSt[u]) <= 1.01;
                        if (u == 0) t.render(octx, c, line, lh, pos, jmp, n, fu, tmp, std::min(freq * std::pow(2, hi / 12), sr * 0.45), nullptr, sample(c.sample), false);
                        else t.render(octx, c, line, lh, pos, jmp, n, fu, tmp, 0, near ? &osc : nullptr, sample(c.sample), true);
                        if (u == 0 && VP.guard.basslock) fundGuard(osc, tmp, n, freq, nullptr);
                        const double pa = std::max(-1.0, std::min(1.0, uPan[u] + pan0)), pl = std::cos((pa + 1) * PI / 4), pr = std::sin((pa + 1) * PI / 4);
                        for (int i = 0; i < n; i++) { const double x = tmp[i] * (g0 + (g1 - g0) * (i + 1) / n); uL[i] += float(x * pl); uR[i] += float(x * pr); }
                    }
                    for (int u = M; u < 8; u++) prev[u] = 0;
                    v.shp[s].run(uL, n, c.warp, c.warpAmt, sr); v.shpR[s].run(uR, n, c.warp, c.warpAmt, sr); v.shp2[s].run(uL, n, c.warp2, c.warpAmt2, sr); v.shp2R[s].run(uR, n, c.warp2, c.warpAmt2, sr);
                    clearCross();
                    if (npost) crossPost(v, s, osc, uL, uR, n, npost);
                    { float* xb = xbuf[s]; float* xp = v.xprev[s]; for (int i = 0; i < n; i++) xb[i] = xp[i] = (uL[i] + uR[i]) * 0.7071f; done[s] = true; }
                    if (c.srcOnly) continue;
                    const float* gb = c.trig == 1 ? hrB : envB; const double lvl = c.level * vg, lp = std::isnan(v.lv[s]) ? lvl : v.lv[s]; v.lv[s] = lvl; srcs[ns++] = s;
                    for (int i = 0; i < n; i++) { const double e = gb[i] * (lp + (lvl - lp) * (i + 1) / n); sL[s][i] += float(uL[i] * e); sR[s][i] += float(uR[i] * e); }
                    continue;
                }
                std::fill(std::begin(v.ugp[s]), std::end(v.ugp[s]), -1.0);
                osc.render(octx, c, line, lh, pos, jmp, n, std::min(freq, sr * 0.45), tmp, 0, nullptr, sample(c.sample), false);
                v.shp[s].run(tmp, n, c.warp, c.warpAmt, sr); v.shp2[s].run(tmp, n, c.warp2, c.warpAmt2, sr);
                clearCross();
                if (npost) crossPost(v, s, osc, tmp, nullptr, n, npost);
                { float* xb = xbuf[s]; float* xp = v.xprev[s]; for (int i = 0; i < n; i++) xb[i] = xp[i] = tmp[i]; done[s] = true; }
                if (VP.guard.basslock) {
                    double r[3]; if (fundGuard(osc, tmp, n, freq, r) && s == 0 && (bassNote < 0 || v.target < bassNote)) { bassNote = v.target; bassDb = 20 * std::log10((r[0] + 1e-6) / (r[1] + 1e-6)); bassAdd = r[2] > 1e-5 ? 20 * std::log10((r[0] + r[2]) / (r[0] + 1e-6)) : 0; }
                } else osc.fg[6] = 0;
                if (c.srcOnly) continue;
                const float* gb = c.trig == 1 ? hrB : envB; const double lvl = c.level * vg, pan = c.pan, gl = std::cos((pan + 1) * PI / 4), gr = std::sin((pan + 1) * PI / 4);
                const double lp = std::isnan(v.lv[s]) ? lvl : v.lv[s]; v.lv[s] = lvl; srcs[ns++] = s;
                for (int i = 0; i < n; i++) { const double x = tmp[i] * gb[i] * (lp + (lvl - lp) * (i + 1) / n); sL[s][i] += float(x * gl); sR[s][i] += float(x * gr); }
            }
            {   // per-voice PURE sample (Trigger / Hit&Run playheads)
                const Pure& pc = VP.pure; v.pureOn = pc.on && pc.ph.mode != PH_RUN;
                const Sample* sm = v.pureOn ? sample(pc.sample) : nullptr;
                if (sm) {
                    double* pos = vpos[2]; uint8_t* jmp = vjmp[2]; PhState& st = v.ph[2];
                    phaseFor(T, 2, st, n, pos, jmp, pc.ph.mode == PH_TRIG || v.released, VP, &v.vals);
                    const float* gb = pc.trig == 1 ? hrB : envB; const double lvl = pc.level * vg, pan = pc.pan, gl = std::cos((pan + 1) * PI / 4), gr = std::sin((pan + 1) * PI / 4);
                    const double tgt = (v.pureKill || (pc.ph.once && st.done)) ? 0 : 1, lp = std::isnan(v.lv[2]) ? lvl : v.lv[2]; v.lv[2] = lvl; srcs[ns++] = 2;
                    v.pPos = pos[n - 1]; float* xpp = v.xprev[2];
                    GOp ops[6]; int nops = pureOps(VP, ops); int npost = 0; pureCross(VP, v, done, n, ops, nops, npost);
                    GCtx gc{baseHz, VP.bpm > 0 ? VP.bpm : 120, &VP.scale, &pt->samples};
                    v.glide.setOps(ops, nops, nops ? &gc : nullptr);
                    for (int i = 0; i < n; i++) {
                        const double ps = pos[i] * (sm->len - 1); double l, r;
                        if (pc.mode == 1) { v.raw.read(*sm, ps, jmp[i], sr); l = v.raw.l; r = v.raw.r; if (v.raw.aa) sled.alias = 1; if (jmp[i]) sled.smooth = 1; }
                        else { v.glide.tick(fft, win, sled, *sm, ps, jmp[i]); l = v.glide.l; r = v.glide.r; }
                        xpp[i] = float((l + r) * 0.5); pL[i] = float(l); pR[i] = float(r);
                        if (npost) { const double m = xpp[i]; v.pzl += (m - v.pzl) * 0.06; pWr[i] = v.pzz <= 0 && v.pzl > 0 ? 1.f : -1.f; v.pzz = v.pzl; }
                    }
                    done[2] = true;
                    if (npost) pureXPost(v, npost, pL, pR, n, pWr);
                    if (!pc.srcOnly) for (int i = 0; i < n; i++) { v.pureGain += (tgt - v.pureGain) * 0.002; const double g = gb[i] * (lp + (lvl - lp) * (i + 1) / n) * v.pureGain; sL[2][i] += float(pL[i] * g * gl); sR[2][i] += float(pR[i] * g * gr); }
                    else { ns--; for (int i = 0; i < n; i++) v.pureGain += (tgt - v.pureGain) * 0.002; }
                }
            }
            const double f0 = baseHz * std::pow(2, oscSemis(VP, P0, 0, v.pitch) / 12);
            meterSrcs(srcs, ns, n);
            voiceOut(VP, v.dist, v.fs, n, f0, v.pitch, v.vel, srcs, ns);
        }
        {   // global PURE sample (Run playhead): keeps moving, notes only open the gate
            const Pure& pc = P.pure; const Sample* sm = (pc.on && pc.ph.mode == PH_RUN) ? sample(pc.sample) : nullptr;
            if (sm) {
                const double* pos = gpos[2]; const uint8_t* jmp = gjmp[2]; const double tg = pc.trig == 1 ? hrGate : gate;
                const double lvl = pc.level, pan = pc.pan, gl = std::cos((pan + 1) * PI / 4), gr = std::sin((pan + 1) * PI / 4);
                std::fill(sL[2], sL[2] + n, 0.f); std::fill(sR[2], sR[2] + n, 0.f);
                GOp ops[6]; const int nops = pureOps(P, ops); GCtx gc{lastF0 > 0 ? lastF0 : 110, P.bpm > 0 ? P.bpm : 120, &P.scale, &pt->samples}; gGlide.setOps(ops, nops, nops ? &gc : nullptr);
                for (int i = 0; i < n; i++) {
                    const double ps = pos[i] * (sm->len - 1); double l, r;
                    if (pc.mode == 1) { gRaw.read(*sm, ps, jmp[i], sr); l = gRaw.l; r = gRaw.r; if (gRaw.aa) sled.alias = 1; if (jmp[i]) sled.smooth = 1; }
                    else { gGlide.tick(fft, win, sled, *sm, ps, jmp[i]); l = gGlide.l; r = gGlide.r; }
                    gpPrev[i] = float((l + r) * 0.5); gGate += (tg - gGate) * 0.003;
                    if (!pc.srcOnly) { sL[2][i] += float(l * gGate * lvl * gl); sR[2][i] += float(r * gGate * lvl * gr); }
                }
                const int one[1] = {2}; meterSrcs(one, 1, n);
                voiceOut(P, gdist, gfs, n, lastF0, lastNote, 0.8, one, 1);
            }
        }
        const Params* PFp = &P;
        if (T.fxVoice && newestV && newestV->active) { Vals o = gv; const Vals& nv = newestV->vals; for (int s2 = 0; s2 < NSRC; s2++) if (nv.has[s2]) { o.v[s2] = nv.v[s2]; o.has[s2] = true; } for (int s2 = 0; s2 < NSRC; s2++) { if (nv.hasSt[s2]) { o.st[s2] = nv.st[s2]; o.hasSt[s2] = true; } } zApplyMods(T, P0, o, PFx); PFp = &PFx; }
        const Params& PF = *PFp;
        if (PF.xblend.on && PF.xblend.glue > 0.001) { const double gg = 1 + P.xblend.glue * 6, nn = std::tanh(gg); for (int i = 0; i < n; i++) { mixL[i] = float(std::tanh(mixL[i] * gg) / nn * (1 / (1 + P.xblend.glue * 0.5))); mixR[i] = float(std::tanh(mixR[i] * gg) / nn * (1 / (1 + P.xblend.glue * 0.5))); } }
        if (PF.xdly.on) dly.process(PF.xdly, mixL, mixR, n, P.bpm > 0 ? P.bpm : 120);
        if (PF.xrev.on) rev.process(PF.xrev, mixL, mixR, n);
        if (PF.xflg.on) flg.process(PF.xflg, mixL, mixR, n);
        comp.process(mixL, mixR, n, PF.comp);
        if (PF.meq.on) meq.process(PF.meq, mixL, mixR, n);
        // output stage: mono-safe lows, DC block, master, switch declick, limiter
        const double mg = PF.master, kLow = 1 - std::exp(-TWO_PI * 120 / sr), rel = std::exp(-1 / (0.08 * sr)), dOut = 1 / (0.004 * sr), dIn = 1 / (0.006 * sr);
        const int HOLD = int(std::round(2000 * sr / 44100));
        double peakGR = 1, outPk = 0;
        for (int i = 0; i < n; i++) {
            double l = mixL[i], r = mixR[i];
            if (P.guard.monobass) {
                lowL[0] += (l - lowL[0]) * kLow; lowL[1] += (lowL[0] - lowL[1]) * kLow; lowR[0] += (r - lowR[0]) * kLow; lowR[1] += (lowR[0] - lowR[1]) * kLow;
                const double m = 0.5 * (lowL[1] + lowR[1]); l = l - lowL[1] + m; r = r - lowR[1] + m;
            }
            const double yl = l - dcxL + 0.9995 * dcL; dcxL = l; dcL = yl; const double yr = r - dcxR + 0.9995 * dcR; dcxR = r; dcR = yr;
            l = yl * mg; r = yr * mg;
            if (duckDir == -1) { duck -= dOut; if (duck <= 0) { duck = 0; duckDir = 1; } }
            else if (duckDir == 1 && !pending) { duck += dIn; if (duck >= 1) { duck = 1; duckDir = 0; } }
            if (duck < 1) { const double dg = duck * duck * (3 - 2 * duck); l *= dg; r *= dg; }
            if (P.guard.limiter) {
                const double pk = std::max(std::abs(l), std::abs(r)), thr = 0.89, want = pk > thr ? thr / pk : 1;
                if (want < gEnd || (want < gCur && gStep >= 0)) { gEnd = std::min(gEnd, want); const double st = (gEnd - gCur) / LA; if (st < gStep || gStep >= 0) gStep = st; }
                if (gStep < 0) { gCur += gStep; if (gCur <= gEnd) { gCur = gEnd; gStep = 0; gHold = HOLD; } }
                else if (gHold > 0) gHold--;
                else { gCur = 1 + (gCur - 1) * rel; gEnd = std::max(gEnd, gCur); }
                const double dl = laL[laW], dr = laR[laW]; laL[laW] = float(l); laR[laW] = float(r); laW = (laW + 1) % LA;
                l = zKnee(dl * gCur); r = zKnee(dr * gCur); if (gCur < peakGR) peakGR = gCur;
            }
            OL[i] = std::isfinite(l) ? float(l) : 0.f; OR[i] = std::isfinite(r) ? float(r) : 0.f;
            const double ao = std::abs(OL[i]) + std::abs(OR[i]); if (ao > outPk) outPk = ao;
        }
        if (peakGR < 0.89) led[3] = 1;
        if (outPk > mtr[5]) mtr[5] = outPk;
        if (peakGR < grHold) grHold = peakGR;
        if (++statusCount >= std::max(1, int(std::round(sr / 128 / 30)))) { statusCount = 0; writeStatus(P0, gv, newestV); }
    }

private:
    // ------------------------------------------------------------ state
    CardBank cards; FFT fft; std::vector<float> win;
    std::vector<std::unique_ptr<Voice>> voices;
    Patch* pt = nullptr; Patch* pending = nullptr; uint64_t curSig = 0, pendingSig = 0; std::atomic<Patch*> retired[16] = {};
    Params Pmod, Pprev, PFx; bool hasPprev = false;
    double sr = 44100; bool eco = false;
    struct Held { int n; double v; } stack[128]; int nstack = 0;
    int age = 0, lastNote = 60; double lastPitch = 60; bool hasLastPitch = false; double lastF0 = 261.6;
    double mw = 0, mwS = 0, pb = 0, pbS = 0;
    PhState gph[3], glfo[3], glfoE[2];
    ZFilter gfs[6]; ZDist gdist; ZGlide gGlide{999}; ZRaw gRaw; double gGate = 0; Led sled; float gpPrev[MAXN] = {}, pL[MAXN], pR[MAXN], pWr[MAXN]; ZComp comp; ZDelay dly; ZReverb rev; ZFlange flg; ZMasterEQ meq;
    double dcL = 0, dcR = 0, dcxL = 0, dcxR = 0, lowL[2] = {}, lowR[2] = {};
    static constexpr int LA = 64; float laL[LA] = {}, laR[LA] = {}; int laW = 0, gHold = 0; double gCur = 1, gEnd = 1, gStep = 0;
    double duck = 1; int duckDir = 0;
    int statusCount = 0; int led[5] = {}; double mtr[6] = {}; double grHold = 1; double bassNote = -1, bassDb = 0, bassAdd = 0;
    // scratch
    float mixL[MAXN], mixR[MAXN], tmp[MAXN], envB[MAXN], hrB[MAXN], vL[MAXN], vR[MAXN], uL[MAXN], uR[MAXN], nzR[MAXN], scratch[MAXN];
    float sL[6][MAXN], sR[6][MAXN], fL[6][MAXN], fR[6][MAXN], xbuf[5][MAXN], xfmBuf[MAXN], xwr[MAXN];
    double vpos[3][MAXN], gpos[3][MAXN]; uint8_t vjmp[3][MAXN], gjmp[3][MAXN];
    float tre[TBL], tim[TBL]; float cr[600], ci[600], nre[N], nim[N];
    double uSt[8], uPan[8], uGn[8];
    OscCtx octx;
    XSpecOp xspecOps[2]; float auxCr[KMAX + 2], auxCi[KMAX + 2];
    struct Post { int t; double a, b; const float* buf; int from, lane; } posts[2], pposts[2];

    const Sample* sample(int id) const { return (pt && id >= 0 && id < int(pt->samples.size())) ? pt->samples[size_t(id)].get() : nullptr; }
    int srcLen(const Params& P, int s) const { const int id = s == 2 ? P.pure.sample : P.osc(s).mode == 1 ? P.osc(s).sample : -2; if (id == -2) return -1; const Sample* sm = sample(id); return sm ? sm->len : 0; }
    static const Ph& phOf(const Params& P, int s) { return s == 0 ? P.osc1.ph : s == 1 ? P.osc2.ph : P.pure.ph; }

    void retire(Patch* p) { for (auto& r : retired) { Patch* e = nullptr; if (r.compare_exchange_strong(e, p)) return; } /* full: keep it alive (leak) rather than free on the audio thread */ }
    void apply(Patch* p, uint64_t sig) {
        if (pt) retire(pt); pt = p; curSig = sig; eco = p->P.guard.eco; hasPprev = false;
        for (auto& v : voices) { for (auto& f : v->fs) f.bl = p->P.guard.basslock; v->hasVPprev = false; }
        for (auto& f : gfs) f.bl = p->P.guard.basslock;
        octx = OscCtx(); octx.sr = sr; octx.eco = eco; octx.bank = &cards; octx.user = &p->userCards; octx.fft = &fft; octx.win = &win; octx.led = &sled; octx.nre = nre; octx.nim = nim; octx.tre = tre; octx.tim = tim; octx.cr = cr; octx.ci = ci;
    }
    void applyPending() { Patch* p = pending; pending = nullptr; apply(p, pendingSig); }
    static uint64_t structSig(const Params& P) {
        uint64_t h = 1469598103934665603ULL; auto m = [&](double x) { h = fnv(h, x); };
        m(P.fxOrder); m(P.sub.on); m(P.pure.on); m(P.pure.mode); m(P.pure.sample); m(P.pure.morph.type); m(P.pure.morph2.type); m(P.guard.monobass); m(P.guard.limiter); m(P.guard.basslock);
        for (int k = 0; k < 2; k++) { const Osc& c = P.osc(k); m(c.on); m(c.mode); m(c.warp); m(c.warp2); m(c.sample); m(c.uni.style); m(c.uni.snap); m(c.srcOnly); m(c.x.on); m(c.x.type); m(c.x.src); m(c.x2.on); m(c.x2.type); m(c.x2.src); }
        for (auto& F : P.f) { m(F.on); m(F.type); m(F.warp); m(F.prev); m(F.in.osc1); m(F.in.osc2); m(F.in.pure); m(F.in.sub); }
        m(P.xpre.on); m(P.xcyc.on); m(P.xcyc.proc); m(P.xdrv.on); m(P.xdrv.chr); m(P.xtone.on); m(P.xcab.on); m(P.xcab.type); m(P.xblend.on); m(P.xdly.on); m(P.xrev.on); m(P.xrev.mode); m(P.xflg.on); m(P.xflg.mode);
        return h;
    }
    void stackRemove(int note) { int j = 0; for (int i = 0; i < nstack; i++) if (stack[i].n != note) stack[j++] = stack[i]; nstack = j; }
    Held monoTarget(const Play& PL) const {
        if (!nstack) return {-1, 0};
        if (PL.prio == 1) { Held b = stack[0]; for (int i = 1; i < nstack; i++) if (stack[i].n < b.n) b = stack[i]; return b; }
        if (PL.prio == 2) { Held b = stack[0]; for (int i = 1; i < nstack; i++) if (stack[i].n > b.n) b = stack[i]; return b; }
        return stack[nstack - 1];
    }
    Voice& freeVoice() { for (auto& v : voices) if (!v->active) return *v; Voice* o = voices[0].get(); for (auto& v : voices) if (v->age < o->age) o = v.get(); return *o; }
    void bassLockStart(Voice& v) {
        if (!pt->P.guard.basslock) return;
        v.osc[0]->phase = 0; v.osc[1]->phase = 0; v.subPh = 0;
        for (int k = 0; k < 2; k++) for (int u = 0; u < v.uniMade[k]; u++) v.uni[k][u]->phase = std::fmod((u + 1) * 0.618034, 1.0);
    }

    // ------------------------------------------------------------ modulation sources
    double lfoVal(const Patch& T, const Ph& L, PhState& st, int n, bool moving, double bpm) {
        if (L.once && std::abs(st.tot) >= 1) { st.tot = 0.999999; st.done = true; }
        const double v = zPhVal(T, L, st.tot);
        if (moving && !st.done) st.tot += zPhCps(T, L, 1, bpm) * n / sr;
        return v;
    }
    double seqVal(const Patch& T, const Seq& O, PhState& st, int n, bool moving, double bpm, bool arp, Vals& out, int srcIdx) {
        const auto& steps = T.steps[size_t(O.steps)]; const int sz = int(steps.size());
        const int len = std::max(1, std::min(sz ? sz : 1, int(O.len) ? int(O.len) : (sz ? sz : 1)));
        if (O.once && st.tot >= len) { st.tot = len - 1e-6; st.done = true; }
        if (st.tot < 0) st.tot = 0;
        const double x = st.tot; const int i = int(std::floor(x)) % len; const double f = x - std::floor(x);
        out.idx[srcIdx] = std::floor(x); out.hasIdx[srcIdx] = true;
        Ph tmpPh; tmpPh.rateMode = O.rateMode; tmpPh.rate = O.rate; tmpPh.sync = O.sync; tmpPh.start = O.start; tmpPh.end = O.end; tmpPh.kind = 1;
        if (moving && !st.done) st.tot += std::abs(zPhCps(T, tmpPh, 1, bpm)) * n / sr;
        auto stepAt = [&](int k) { return k < sz ? steps[size_t(k)] : std::nan(""); };
        if (arp) {
            int k = i, g = 0; while (std::isnan(stepAt(k)) && g++ < len) k = (k - 1 + len) % len;
            double sm = std::isfinite(stepAt(k)) ? stepAt(k) : 0;
            if (O.pure) {
                const double nt = out.hasNote ? out.note : 60, Tt = nt + sm; double best = Tt, bd = 99;
                for (int j = 0; j < len; j++) { const double q = stepAt(j); if (!std::isfinite(q)) continue; const double pc = std::fmod(std::fmod(q, 12.0) + 12, 12.0); for (int oc = -1; oc <= 1; oc++) { const double c = std::round((Tt - pc) / 12 + oc) * 12 + pc, dd = std::abs(c - Tt) + (c > Tt ? 0.01 : 0); if (dd < bd) { bd = dd; best = c; } } }
                sm = best - nt;
            }
            out.st[srcIdx] = sm; out.hasSt[srcIdx] = true; return clamp01(0.5 + sm / 48);
        }
        const double a = std::isfinite(stepAt(i)) ? stepAt(i) : 0, b = std::isfinite(stepAt((i + 1) % len)) ? stepAt((i + 1) % len) : 0, sm = clamp01(O.smooth);
        if (sm > 0.001 && f > 1 - sm) { double t = (f - (1 - sm)) / sm; t = t * t * (3 - 2 * t); return a + (b - a) * t; }
        return a;
    }
    // slot s (0..4) as a mod source: its object for the current kind
    static const Ph& slotLfo(const Params& P, int s) { if (s >= 2) { if (P.mk[s].kind == SK_LFO) return s == 2 ? P.lfo1 : s == 3 ? P.lfo2 : P.lfo3; } return P.mk[s].lfo; }
    static const EnvP& slotEnv(const Params& P, int s) { if (s < 2 && P.mk[s].kind == SK_ENV) return s == 0 ? P.env2 : P.env3; return P.mk[s].env; }
    static const Seq& slotSeq(const Params& P, int s, int kind) { return kind == SK_ARP ? P.mk[s].arp : P.mk[s].seq; }
    static int slotMode(const Params& P, int s, int kind) { return kind == SK_LFO ? slotLfo(P, s).mode : slotSeq(P, s, kind).mode; }
    double slotVal(const Patch& T, const Params& P, const Params& PS, int s, int kind, PhState& st, int n, bool moving, Vals& o) {
        const double bpm = P.bpm > 0 ? P.bpm : 120;
        if (kind == SK_LFO) return lfoVal(T, slotLfo(PS, s), st, n, moving, bpm);
        return seqVal(T, slotSeq(PS, s, kind), st, n, moving, bpm, kind == SK_ARP, o, s + 1);
    }
    void globalVals(const Patch& T, const Params& P, int n, Vals& g) {
        for (int i = 0; i < 4; i++) { const Macro& m = P.macros[i]; g.set(SRC_M1 + i, m.min + m.v * (m.max - m.min)); }
        mwS += (mw - mwS) * (1 - std::exp(-n / (std::max(0.001, P.mwSmooth) * sr))); g.set(SRC_MW, mwS);
        pbS += (pb - pbS) * (1 - std::exp(-n / (0.008 * sr))); g.set(SRC_PB, (pbS + 1) / 2);
        const Params& PS = hasPprev ? Pprev : P;
        for (int s = 0; s < 5; s++) {
            const int kind = slotKind(P, s); if (kind == SK_ENV) continue;
            if (slotMode(PS, s, kind) != PH_RUN) continue;
            g.set(s + 1, slotVal(T, P, PS, s, kind, s >= 2 ? glfo[s - 2] : glfoE[s], n, true, g));
        }
        for (int s = 0; s < NSRC; s++) if (P.inv[s] && g.has[s]) g.v[s] = 1 - g.v[s];
    }
    void voiceVals(const Patch& T, Voice& v, const Params& P, int n, const Vals& gv) {
        Vals& o = v.vals; o = gv;
        o.set(SRC_ENV1, v.env.v); o.note = v.note; o.hasNote = true;
        const Params& PS = v.hasVPprev ? v.VPprev : P;
        for (int s = 0; s < 5; s++) {
            const int kind = slotKind(P, s);
            if (kind == SK_ENV) {
                ZEnv& E = s >= 2 ? v.menvL[s - 2] : s == 0 ? v.menv2 : v.menv3; const EnvP& O = slotEnv(PS, s);
                if (O.retrig >= 1 && O.retrig <= 5 && !v.released) { const int rs = O.retrig - 1; if (v.hasStepPrev[rs] && (!v.hasStepSeen[s] || v.stepPrev[rs] != v.stepSeen[s])) { if (v.hasStepSeen[s]) E.on(false); v.stepSeen[s] = v.stepPrev[rs]; v.hasStepSeen[s] = true; } }
                E.run(scratch, n, O, sr); o.set(s + 1, E.v); continue;
            }
            const int mode = slotMode(PS, s, kind); if (mode == PH_RUN) continue;
            o.set(s + 1, slotVal(T, P, PS, s, kind, s >= 2 ? v.lfo[s - 2] : v.lfoE[s], n, mode == PH_TRIG || v.released, o));
        }
        for (int s = 0; s < 5; s++) if (o.hasIdx[s + 1]) { v.stepPrev[s] = o.idx[s + 1]; v.hasStepPrev[s] = true; }
        o.set(SRC_VEL, v.vel); o.velr = v.vel; o.note = v.note; o.set(SRC_KEY, clamp01(0.5 + (v.note - P.keyC) / (P.keyR != 0 ? P.keyR : 48)));
        static const int IV[] = {SRC_ENV1, SRC_ENV2, SRC_ENV3, SRC_LFO1, SRC_LFO2, SRC_LFO3, SRC_VEL, SRC_KEY};
        for (int k : IV) if (P.inv[k] && o.has[k] && !gv.has[k]) { o.v[k] = 1 - o.v[k]; if (o.hasSt[k]) o.st[k] = -o.st[k]; }
    }
    void phaseFor(const Patch& T, int s, PhState& st, int n, double* pos, uint8_t* jmp, bool moving, const Params& P, const Vals* vals) {
        const Ph& p = phOf(P, s); const int len = srcLen(P, s); const double lenSec = len > 0 ? len / sr : 1;
        const double cps = zPhCps(T, p, lenSec, P.bpm > 0 ? P.bpm : 120), thr = len > 0 ? std::max(0.0005, 0.02 * sr / len) : 0.05, g = 1 - std::exp(-1 / (0.003 * sr));
        const int D = p.drive;
        if (D >= 0 && vals && vals->has[D]) {
            const int sk = (D >= SRC_ENV2 && D <= SRC_LFO3) ? slotKind(P, D - 1) : -1;
            if (D == SRC_KEY || D == SRC_VEL || sk == SK_SEQ || sk == SK_ARP) driveSec(T, st, p, D, sk, *vals, cps, n, pos, jmp, P.guard.smooth, thr, g);
            else zDrive(st, p, p.drc >= 0 ? zRc(T.curves[size_t(p.drc)], vals->v[D]) : vals->v[D], n, pos, jmp, P.guard.smooth, thr, g);
        } else zAdvance(T, st, p, cps, n, pos, jmp, moving, P.guard.smooth, thr, g, sr);
    }
    void driveSec(const Patch& T, PhState& st, const Ph& p, int D, int sk, const Vals& vals, double cps, int n, double* pos, uint8_t* jmp, bool smoothOn, double thr, double g) {
        double s, id;
        if (D == SRC_VEL) { s = zChipPos(T, p.chips, std::round(vals.velr * 127), 1, 127); id = -1e9; }
        else if (D == SRC_KEY || sk == SK_ARP) { const double nt = (vals.hasNote ? vals.note : 60) + (sk == SK_ARP && vals.hasSt[D] ? vals.st[D] : 0); s = zChipPos(T, p.chips, nt, 36, 84); id = sk == SK_ARP ? (vals.hasIdx[D] ? vals.idx[D] : 0) * 1e4 + nt : nt; }
        else { s = vals.v[D]; id = vals.hasIdx[D] ? vals.idx[D] : 0; }
        if (p.drc >= 0) s = zRc(T.curves[size_t(p.drc)], s);
        const double Ld = clamp01(p.dlen); const bool pp = p.dmode == 1;
        if (p.dretrig == 1) id = std::round(s * 1000);
        if (!st.hasId || st.dsId != id || st.ds < 0) { st.dsId = id; st.hasId = true; st.ds = clamp01(s); st.du = 0; }
        const double inc = Ld > 1e-4 ? std::abs(cps) / sr / Ld : 0, span = p.end - p.start;
        for (int i = 0; i < n; i++) {
            const double u = st.du, w = std::fmod(u, 2.0), f = pp ? (w < 1 ? w : 2 - w) : std::min(1.0, u);
            const double t = p.start + std::min(1.0, st.ds + Ld * f) * span; int j = 0;
            if (!st.init) { st.sm = t; st.init = true; j = 1; }
            else if (std::abs(t - st.prevT) > thr * 4) { st.sm = t; j = 1; }
            else st.sm = smoothOn ? st.sm + (t - st.sm) * g : t;
            st.prevT = t; pos[i] = st.sm; jmp[i] = uint8_t(j);
            if (inc) st.du = pp ? u + inc : std::min(1.0, u + inc);
        }
    }

    // ------------------------------------------------------------ unison, tuning, bass lock
    int uniPlan(const Params& VP, int s, Voice& v, double f0) {
        const Uni& U = VP.osc(s).uni;
        const double Nf = std::min(eco ? 3.0 : 8.0, std::max(1.0, U.voices)); const int M = int(std::ceil(Nf - 1e-6)); if (M <= 1) return 1;
        const bool uni = U.style == 0, bl = VP.guard.basslock;
        const double det = clamp01(U.detune), spr = clamp01(U.spread);
        const std::vector<double>* L = nullptr; static const std::vector<double> Z0{0};
        if (!uni) { if (U.style == 1) L = (U.custom >= 0 && !pt->customs[size_t(U.custom)].empty()) ? &pt->customs[size_t(U.custom)] : &Z0; else { L = uniStyle(E_UNISTYLE.names[U.style]); if (!L) L = &Z0; } }
        const double cents = det * det * (uni ? 50 : 14), w = clamp01((140 - f0) / 40);
        double gs = 0;
        for (int u = 0; u < M; u++) {
            double iv = 0;
            if (L) { const int ls = int(L->size()); iv = (*L)[size_t(u % ls)] + 12 * std::floor(double(u) / ls); if (U.snap == 1) iv = zSnapNote(v.target + iv, VP.scale) - v.target; }
            double c = UNI_ORDER[u] * cents;
            if (bl && c) { const double df = 110 * (std::pow(2, std::abs(c) / 1200) - 1); c = (c < 0 ? -1 : 1) * std::min(100.0, 1200 * std::log2(1 + df / std::max(20.0, f0))); }
            uSt[u] = iv + c / 100;
            uPan[u] = std::max(-1.0, std::min(1.0, UNI_ORDER[u] * spr));
            double gg = clamp01(Nf - u); if (bl && uni && u > 0) gg *= 1 - 0.5 * w;
            uGn[u] = gg; gs += gg * gg;
        }
        const double nrm = 1 / std::sqrt(std::max(1e-9, gs)); for (int u = 0; u < M; u++) uGn[u] *= nrm;
        return M;
    }
    double oscSemis(const Params& VP, const Params& P0, int s, double pitch) const {
        const Osc& c = VP.osc(s); double st = c.oct * 12 + c.semi + c.fine / 100;
        if (VP.guard.basslock) { const Osc& r = P0.osc(s); const double st0 = r.oct * 12 + r.semi + r.fine / 100; if (st != st0) st = st0 + (st - st0) * (0.25 + 0.75 * clamp01((pitch - 24) / 12)); }
        return st;
    }
    bool fundGuard(ZTable& osc, float* buf, int n, double f0, double* out) {
        double* g = osc.fg; const double w = clamp01((140 - f0) / 40);
        if (w <= 0) { g[6] = 0; return false; }
        const double inc = osc.incB, kk = std::min(0.5, inc * 0.5); double ph = osc.ph0;
        double c1 = g[0], s1 = g[1], c2 = g[2], s2 = g[3], c3 = g[4], s3 = g[5];
        const double m1 = 2 * std::hypot(c1, s1), ref = 2 * std::max(std::hypot(c2, s2), std::hypot(c3, s3));
        const double want = ref * 0.6, tgt = m1 < want ? std::min(ref, (want - m1) * w) : 0, a0 = g[6], a1 = a0 + (tgt - a0) * 0.25;
        const double uc = m1 > 1e-5 ? 2 * c1 / m1 : 0, us = m1 > 1e-5 ? 2 * s1 / m1 : 1;
        const float* Z = ZT();
        for (int i = 0; i < n; i++) {
            const int j = int(ph * 4096); const double sn = Z[j & 4095], cs = Z[(j + 1024) & 4095]; const int j2 = j * 2, j3 = j * 3; const double x = buf[i];
            c1 += (x * cs - c1) * kk; s1 += (x * sn - s1) * kk;
            c2 += (x * Z[(j2 + 1024) & 4095] - c2) * kk; s2 += (x * Z[j2 & 4095] - s2) * kk;
            c3 += (x * Z[(j3 + 1024) & 4095] - c3) * kk; s3 += (x * Z[j3 & 4095] - s3) * kk;
            buf[i] = float(x + (a0 + (a1 - a0) * (i + 1) / n) * (uc * cs + us * sn));
            ph += inc; if (ph >= 1) ph -= 1;
        }
        g[0] = c1; g[1] = s1; g[2] = c2; g[3] = s2; g[4] = c3; g[5] = s3; g[6] = a1;
        if (out) { out[0] = m1; out[1] = ref; out[2] = a1; }
        return true;
    }
    void meterSrcs(const int* srcs, int ns, int n) {
        for (int q = 0; q < ns; q++) { const int k = srcs[q]; double pk = mtr[k]; for (int i = 0; i < n; i += 4) { const double x = std::abs(sL[k][i]) + std::abs(sR[k][i]); if (x > pk) pk = x; } mtr[k] = pk; }
    }

    // ------------------------------------------------------------ cross synthesis (osc ← osc / sub / noise; PURE: sampler port)
    int pureOps(const Params& VP, GOp* out) {
        const Pure& pc = VP.pure; int n = 0; if (pc.mode == 1) return 0;
        for (const Morph* M : {&pc.morph, &pc.morph2}) if (M->type != MO_NONE) out[n++] = {M->type, clamp01(M->a), clamp01(M->b), M->smp, false, 0};
        return n;
    }
    // cross lanes on the PURE sample: spectral ones go into the glide reader, the rest run on its output
    void pureCross(const Params& VP, Voice& v, const bool* done, int n, GOp* ops, int& nops, int& npost) {
        const Pure& pc = VP.pure; npost = 0;
        for (int li = 0; li < 2; li++) {
            const XLane& X = li ? pc.x2 : pc.x; if (!X.on) continue;
            int from = X.src != 0 ? X.src - 1 : (VP.osc1.on ? 0 : 1);
            const bool fromOn = from == 0 ? VP.osc1.on : from == 1 ? VP.osc2.on : from == 3 ? VP.sub.on : from == 4 ? VP.noise.on : false;
            if (from == 2 || !fromOn) continue;
            const float* buf = done[from] ? xbuf[from] : v.xprev[from]; const double a = clamp01(X.a), b = clamp01(X.b);
            if (isXSpec(X.type)) { if (pc.mode == 1) continue; v.glide.feedX(li, buf, n); if (nops < 6) ops[nops++] = {X.type, a, b, -1, true, li}; }
            else pposts[npost++] = {X.type, a, b, buf, from, li};
        }
    }
    void pureXPost(Voice& v, int npost, float* L, float* R, int n, const float* cw) {
        int own = 0;
        for (int q = 0; q < npost; q++) {
            const Post& op = pposts[q];
            if (op.t == X_RING || op.t == X_IMPOSE || op.t == X_CYCLES) { posts[own++] = op; continue; }
            const float* sb = op.buf; const double a = op.a, b = op.b; double rm = 0; for (int i = 0; i < n; i++) rm += double(sb[i]) * sb[i]; const double nrm = 0.5 / (std::sqrt(rm / n) + 1e-6);
            auto& S = v.pxs[op.lane]; const int M = 8191;
            if (op.t == X_FM) {
                const double D = 1 + a * a * 0.002 * sr;
                for (int i = 0; i < n; i++) { S.L[size_t(S.w)] = L[i]; S.R[size_t(S.w)] = R[i]; const double m = std::max(-1.0, std::min(1.0, sb[i] * nrm)), d = D * (1 + m * (0.4 + b * 0.6)), rp = S.w - d; const int i0 = int(std::floor(rp)); const double f = rp - i0; const int j0 = i0 & M, j1 = (i0 + 1) & M; L[i] = float(S.L[size_t(j0)] + (S.L[size_t(j1)] - S.L[size_t(j0)]) * f); R[i] = float(S.R[size_t(j0)] + (S.R[size_t(j1)] - S.R[size_t(j0)]) * f); S.w = (S.w + 1) & M; }
            } else if (op.t == X_SYNC) {
                const float* sw = op.from < 2 ? v.osc[op.from]->wr : nullptr; const double kz = 1 - std::exp(-TWO_PI * 400 / sr); const int XF = 48;
                for (int i = 0; i < n; i++) {
                    S.L[size_t(S.w)] = L[i]; S.R[size_t(S.w)] = R[i]; S.cnt++;
                    bool wrap; if (sw) wrap = sw[i] >= 0; else { S.lp += (sb[i] - S.lp) * kz; wrap = S.last <= 0 && S.lp > 0; S.last = S.lp; }
                    if (wrap && S.cnt > 8) { S.per = S.cnt; S.cnt = 0; const int G = std::max(32, std::min(4000, int(std::round(S.per * (1 + b * 3))))); S.rd0 = S.rd; S.rd = S.w - G; S.fade = 0; }
                    const int j = S.rd & M, j0 = S.rd0 & M; double yl = S.L[size_t(j)], yr = S.R[size_t(j)];
                    if (S.fade < 1) { S.fade = std::min(1.0, S.fade + 1.0 / XF); yl = S.L[size_t(j0)] * (1 - S.fade) + yl * S.fade; yr = S.R[size_t(j0)] * (1 - S.fade) + yr * S.fade; S.rd0++; }
                    S.rd++; L[i] = float(L[i] * (1 - a) + yl * a); R[i] = float(R[i] * (1 - a) + yr * a); S.w = (S.w + 1) & M;
                }
            }
        }
        if (own) { pureCarrier.reset(); std::copy(cw, cw + n, pureCarrier.wr); crossPost(v, 2, pureCarrier, L, R, n, own); }
    }
    ZTable pureCarrier{0};
    // the PURE sample as a spectral source: its harmonic envelope at the current playhead
    float pSc[KMAX + 2], pSi[KMAX + 2];
    bool pureSpec(const Params& VP, Voice& v, XSrc& S, uint64_t& sig) {
        const Pure& pc = VP.pure; const Sample* smp = sample(pc.sample); if (!smp) return false;
        const double posN = pc.ph.mode == PH_RUN ? gpos[2][0] : v.pPos, pe = std::min(smp->F - 1.001, std::max(0.0, posN * (smp->len - 1) / H)); const int fi = int(std::floor(pe));
        const double f0 = smp->f0[size_t(fi)] > 30 ? smp->f0[size_t(fi)] : 110, binHz = smp->sr / N; const Phases& PH = ZPH(); int K = 0;
        for (int k = 1; k <= KMAX; k++) { const double b = k * f0 / binHz; if (b >= B - 2) break; const int bi = int(std::floor(b)); const double bt = b - bi; const size_t o = size_t(fi) * B + size_t(bi); const double e = smp->envT[o] + (smp->envT[o + 1] - smp->envT[o]) * bt; pSc[k] = float(e * PH.c[k]); pSi[k] = float(e * PH.s[k]); K = k; }
        S = {pSc, pSi, K, f0}; sig = fnv(fnv(555, pc.sample), fi); return true;
    }
    void crossOrder(const Params& VP, int* o) {
        o[0] = 0; o[1] = 1;
        auto laneSrc = [](const XLane& X, int a) { return X.src != 0 ? X.src - 1 : (a == 0 ? 1 : 0); };   // 0 osc1 1 osc2 2 pure 3 sub 4 noise
        auto has = [&](int a, int b) { const Osc& c = VP.osc(a); if (!c.on) return false; for (const XLane* X : {&c.x, &c.x2}) if (X->on && laneSrc(*X, a) == b) return true; return false; };
        if (has(0, 1) && !has(1, 0)) { o[0] = 1; o[1] = 0; }
    }
    void clearCross() { octx.xspec = nullptr; octx.nxspec = 0; octx.xkey = 0; octx.fmBuf = nullptr; octx.syW = nullptr; }
    int crossPrep(const Patch& T, const Params& VP, int s, Voice& v, double freq, double baseHz, const bool* done, int n) {
        clearCross(); const Osc& c = VP.osc(s);
        if (!c.x.on && !c.x2.on) return 0;
        int nspec = 0, npost = 0; uint64_t key = 0;
        for (int ln = 0; ln < 2; ln++) {
            const XLane& X = ln ? c.x2 : c.x; if (!X.on) continue;
            int from = X.src != 0 ? X.src - 1 : (s == 0 ? 1 : 0);
            if (from == s) continue;
            const bool fromOn = from == 0 ? VP.osc1.on : from == 1 ? VP.osc2.on : from == 2 ? VP.pure.on : from == 3 ? VP.sub.on : VP.noise.on;
            if (!fromOn) { if (X.src == 0) { if (!VP.pure.on) continue; from = 2; } else continue; }
            const double a = clamp01(X.a), b = clamp01(X.b); const bool osrc = from < 2;
            const float* sbuf = from == 2 ? (VP.pure.ph.mode == PH_RUN ? gpPrev : v.xprev[2]) : done[from] ? xbuf[from] : v.xprev[from];
            if (isXSpec(X.type)) {
                XSrc S; uint64_t sig = 0;
                if (from == 2) { if (!pureSpec(VP, v, S, sig)) continue; }
                else if (!osrc) { auxSpec(VP, v, from, n, S, sig); }
                else { const ZTable& t = *v.osc[from]; if (!t.hK) continue; S.cr = t.hcr; S.ci = t.hci; S.K = t.hK; S.f = t.hf; sig = fnv(t.key, std::round(t.hf)); }
                xspecOps[nspec++] = {X.type, a, b, S};
                key = fnv(key, X.type); key = fnv(key, std::round(a * 200)); key = fnv(key, std::round(b * 200)); key ^= sig; key *= 1099511628211ULL;
            } else if (X.type == X_FM) {
                const double fS = from == 2 ? 1500 : from == 3 ? v.subHz : from == 4 ? 4000 : baseHz * std::pow(2, oscSemis(VP, pt->P, from, v.pitch) / 12);
                double d = a * a * 1.2 * std::min(1.0, std::sqrt(500 / std::max(20.0, freq)));
                const double resMax = 0.3 * sr; if ((TWO_PI * d + 1) * fS > resMax) d = std::max(0.0, (resMax / fS - 1) / TWO_PI);
                double rm = 0; for (int i = 0; i < n; i++) rm += double(sbuf[i]) * sbuf[i]; const double nrm = 1 / (std::sqrt(rm / n) * 1.414 + 1e-4);
                XState& st = v.xs[s][ln][X_FM]; const double k = 1 - std::exp(-TWO_PI * (200 + 18000 * (1 - b) * (1 - b)) / sr);
                for (int i = 0; i < n; i++) { st.lp += (sbuf[i] * nrm - st.lp) * k; xfmBuf[i] = float(st.lp); }
                octx.fmBuf = xfmBuf; octx.fmD = d; octx.fmRes = (TWO_PI * d + 1) * fS;
            } else if (X.type == X_SYNC) {
                const float* wr;
                if (!osrc) {
                    XState& st = v.xs[s][0][15]; const double k = 1 - std::exp(-TWO_PI * 400 / sr);
                    for (int i = 0; i < n; i++) { st.lp += (sbuf[i] - st.lp) * k; st.gap++; xwr[i] = (st.last <= 0 && st.lp > 0 && st.gap > sr / 1500) ? 0.f : -1.f; if (xwr[i] == 0) st.gap = 0; st.last = st.lp; }
                    wr = xwr;
                } else wr = v.osc[from]->wr;
                octx.syW = wr; octx.sySoft = std::max(2, int(std::round((0.05 + b * b * 3) * 0.001 * sr))); octx.syWin = 1 - a;
            } else posts[npost++] = {X.type, a, b, sbuf, from, ln};
        }
        if (nspec) { octx.xspec = xspecOps; octx.nxspec = nspec; octx.xkey = key; }
        return npost;
    }
    void auxSpec(const Params& VP, Voice& v, int from, int n, XSrc& S, uint64_t& sig) {
        const Phases& PH = ZPH();
        if (from == 3) {
            const double rd = VP.sub.round; std::fill(auxCr, auxCr + 5, 0.f); std::fill(auxCi, auxCi + 5, 0.f);
            auxCr[1] = PH.c[1]; auxCi[1] = PH.s[1]; auxCr[3] = rd * 0.3 * PH.c[3]; auxCi[3] = rd * 0.3 * PH.s[3];
            S = {auxCr, auxCi, 3, v.subHz > 0 ? v.subHz : 55}; sig = fnv(77, std::round(rd * 20)); return;
        }
        const Noise& Nz = VP.noise; const int col = Nz.color; const double tone = Nz.tone, f = 40; const int K = std::min(KMAX, int(std::floor(0.45 * sr / f)));
        v.nzT += n; if (v.nzT > 0.06 * sr) { v.nzT = 0; v.nzSeed = (v.nzSeed + 1) % 100000; }
        for (int k = 1; k <= K; k++) {
            const double hz = k * f; double e = col == 1 ? 1 / std::sqrt(double(k)) : col == 2 ? 1.0 / k : col == 3 ? std::sqrt(double(k) / K) : 0.35;
            if (tone < -0.02) { const double fc = 20000 * std::pow(150.0 / 20000, -tone); e /= std::sqrt(1 + (hz / fc) * (hz / fc)); } else if (tone > 0.02) { const double fc = 20 * std::pow(400.0, tone); e *= hz / std::sqrt(hz * hz + fc * fc); }
            const double p = zHash(k * 7907 + v.nzSeed * 131 + 11) * TWO_PI; auxCr[k] = e * std::cos(p); auxCi[k] = e * std::sin(p);
        }
        S = {auxCr, auxCi, K, f}; sig = fnv(fnv(fnv(99, col), std::round(tone * 20)), v.nzSeed);
    }
    void crossPost(Voice& v, int s, ZTable& carrier, float* x, float* x2, int n, int npost) {
        for (int q = 0; q < npost; q++) {
            const Post& op = posts[q]; const float* sb = op.buf; const double a = op.a, b = op.b; XState& st = v.xs[s][op.lane][op.t];
            double rm = 0; for (int i = 0; i < n; i++) rm += double(sb[i]) * sb[i]; const double srms = std::sqrt(rm / n) + 1e-6;
            if (op.t == X_RING) {
                const double nrm = 0.707 / srms, gc = 1 / std::sqrt(b * b + (1 - b) * (1 - b) * 0.5);
                for (int i = 0; i < n; i++) { const float m = float(1 - a + a * (b + (1 - b) * sb[i] * nrm) * gc); x[i] *= m; if (x2) x2[i] *= m; }
            } else if (op.t == X_IMPOSE) {
                const double tau = 0.001 + b * b * 0.2, k = 1 - std::exp(-1 / (tau * sr)), kd = std::exp(-1 / (2 * sr));
                for (int i = 0; i < n; i++) { st.e += (std::abs(sb[i]) - st.e) * k; st.pk = std::max({st.e, st.pk * kd, 1e-4}); const float m = float(1 - a + a * st.e / st.pk); x[i] *= m; if (x2) x2[i] *= m; }
            } else if (op.t == X_CYCLES) {
                const int Nn = 1 + int(std::round(b * 7)); const float* cw = carrier.wr; const float* sw = op.from < 2 ? v.osc[op.from]->wr : nullptr; const double kz = 1 - std::exp(-TWO_PI * 400 / sr), kw = 1.0 / 48;
                double rx = 0; for (int i = 0; i < n; i++) rx += double(x[i]) * x[i]; st.rx += (std::sqrt(rx / n) - st.rx) * 0.3; st.rs += (srms - st.rs) * 0.3;
                const double sc = st.rx / std::max(1e-5, st.rs);
                for (int i = 0; i < n; i++) {
                    bool swr = false; if (sw) swr = sw[i] >= 0; else { st.lp += (sb[i] - st.lp) * kz; swr = st.last <= 0 && st.lp > 0; st.last = st.lp; }
                    if (st.seg == 0 && cw[i] >= 0 && ++st.cnt >= Nn) { st.seg = 1; st.cnt = 0; } else if (st.seg == 1 && swr && ++st.cnt >= Nn) { st.seg = 0; st.cnt = 0; }
                    st.w += ((st.seg ? 1 : 0) - st.w) * kw; const double w = st.w * a, add = sb[i] * sc * w;
                    x[i] = float(x[i] * (1 - w) + add); if (x2) x2[i] = float(x2[i] * (1 - w) + add);
                }
            }
        }
    }

    // ------------------------------------------------------------ filters + voice FX routing
    void route(const Params& VP, ZFilter* fs, int n, double f0, double note, const int* srcs, int ns, float* mL, float* mR, const bool* eat) {
        // route keys: 0 osc1 1 osc2 2 pure 3 sub 4 noise 5 fx
        int used[6] = {}; const Filt* slots = VP.f;
        bool ins[6][6] = {}; bool hasIns[6] = {};
        for (int j = 0; j < 6; j++) {
            const Filt& F = slots[j]; if (!F.on) continue; hasIns[j] = true;
            bool fx = false; for (int k = 0; k < 5; k++) if (F.in.get(k)) { if (eat && eat[k]) fx = true; else ins[j][k] = true; }
            if (fx) ins[j][5] = true;
        }
        for (int j = 0; j < 6; j++) if (hasIns[j]) for (int k = 0; k < 6; k++) if (ins[j][k]) used[k]++;
        for (int q = 0; q < ns; q++) { const int k = srcs[q]; if (!used[k]) for (int i = 0; i < n; i++) { mL[i] += sL[k][i]; mR[i] += sR[k][i]; } }
        bool prevOk = false;
        for (int j = 0; j < 6; j++) {
            const Filt& F = slots[j]; if (!F.on) { prevOk = false; continue; }
            float* bL = fL[j]; float* bR = fR[j]; bool has = false; std::fill(bL, bL + n, 0.f); std::fill(bR, bR + n, 0.f);
            for (int q = 0; q < ns; q++) { const int k = srcs[q]; if (ins[j][k]) { const float g = 1.f / used[k]; for (int i = 0; i < n; i++) { bL[i] += sL[k][i] * g; bR[i] += sR[k][i] * g; } has = true; } }
            if (F.prev && prevOk) { for (int i = 0; i < n; i++) { bL[i] += fL[j - 1][i]; bR[i] += fR[j - 1][i]; } has = true; }
            if (!has) { prevOk = false; continue; }
            fs[j].process(F, bL, bR, n, f0, note); prevOk = true;
            const bool consumed = j < 5 && slots[j + 1].on && slots[j + 1].prev;
            if (!consumed) for (int i = 0; i < n; i++) { mL[i] += bL[i]; mR[i] += bR[i]; }
        }
    }
    void voiceOut(const Params& VP, ZDist& dist, ZFilter* fs, int n, double f0, double note, double vel, const int* srcs, int ns) {
        if (!ZDist::active(VP)) { route(VP, fs, n, f0, note, srcs, ns, mixL, mixR, nullptr); return; }
        FxCoefs co; zFxCoefs(VP, f0, sr, co);
        if (VP.fxOrder == 0) {
            const bool pin[3] = {VP.xpre.inO1, VP.xpre.inO2, VP.xpre.inPure}; bool eat[5] = {}; bool any = false;
            std::fill(sL[5], sL[5] + n, 0.f); std::fill(sR[5], sR[5] + n, 0.f);
            for (int q = 0; q < ns; q++) { const int k = srcs[q]; if (k < 3 && pin[k]) { eat[k] = true; any = true; for (int i = 0; i < n; i++) { sL[5][i] += sL[k][i]; sR[5][i] += sR[k][i]; } } }
            if (!any) { route(VP, fs, n, f0, note, srcs, ns, mixL, mixR, nullptr); return; }
            dist.process(VP, co, sL[5], sR[5], n, f0, vel);
            int s2[6]; int n2 = 0; for (int q = 0; q < ns; q++) if (!eat[srcs[q]]) s2[n2++] = srcs[q]; s2[n2++] = 5;
            route(VP, fs, n, f0, note, s2, n2, mixL, mixR, eat);
        } else {
            std::fill(vL, vL + n, 0.f); std::fill(vR, vR + n, 0.f);
            bool subRouted = false; for (auto& F : VP.f) if (F.on && F.in.sub) subRouted = true;
            bool hasSub = false; for (int q = 0; q < ns; q++) if (srcs[q] == 3) hasSub = !subRouted;
            int s2[6]; int n2 = 0; for (int q = 0; q < ns; q++) if (!(hasSub && srcs[q] == 3)) s2[n2++] = srcs[q];
            route(VP, fs, n, f0, note, s2, n2, vL, vR, nullptr);
            dist.process(VP, co, vL, vR, n, f0, vel);
            for (int i = 0; i < n; i++) { mixL[i] += vL[i]; mixR[i] += vR[i]; }
            if (hasSub) for (int i = 0; i < n; i++) { mixL[i] += sL[3][i]; mixR[i] += sR[3][i]; }
        }
    }

    // ------------------------------------------------------------ status
    void writeStatus(const Params& P0, const Vals& gv, Voice* newest) {
        statusSeq.fetch_add(1, std::memory_order_acq_rel);
        Status& S = status; const Patch& T = *pt;
        S.voices = activeVoices(); S.load = load; S.gr = grHold; grHold = 1;
        for (int k = 0; k < 6; k++) S.meter[k] = mtr[k];
        led[0] |= sled.smooth; led[1] |= sled.alias; led[2] |= sled.trans; sled = Led();
        for (int k = 0; k < 5; k++) S.led[k] = led[k];
        for (int b = 0; b < 3; b++) { S.comp[b][0] = comp.mIn[b]; S.comp[b][1] = comp.mOut[b]; S.comp[b][2] = comp.mGr[b]; }
        S.bass[0] = bassNote; S.bass[1] = bassDb; S.bass[2] = bassAdd;
        Voice* act[NV]; int na = 0; for (auto& v : voices) if (v->active) act[na++] = v.get(); S.nAct = na;
        for (int s = 0; s < 3; s++) {
            const Ph& p = s < 2 ? P0.osc(s).ph : P0.pure.ph;
            auto f = [&](const PhState& st) { return (p.once && st.done) ? 0.999 : zFrac(st.tot + p.offset); };
            if (p.mode == PH_RUN) { S.nphx[s] = 1; S.phx[s][0] = f(gph[s]); S.npos[s] = 1; S.pos[s][0] = gpos[s][0]; }
            else { S.nphx[s] = na; S.npos[s] = na; for (int i = 0; i < na; i++) { S.phx[s][i] = f(act[i]->ph[s]); S.pos[s][i] = act[i]->ph[s].sm; } }
        }
        for (int i = 0; i < na; i++) { S.env[i][0] = act[i]->env.monX(P0.env); S.env[i][1] = act[i]->env.v; S.env[i][2] = act[i]->env.st == 6 ? 1 : 0; }
        Vals live = gv; if (newest) live = newest->vals;
        for (int s = 0; s < NSRC; s++) { S.liveHas[s] = live.has[s]; S.live[s] = live.v[s]; }
        for (int sl = 0; sl < 5; sl++) {
            const int kind = slotKind(P0, sl); S.lfoOn[sl] = false; S.menvOn[sl] = false;
            if (kind == SK_ENV) { S.menvOn[sl] = true; S.nmenv[sl] = na; const EnvP& O = slotEnv(P0, sl); for (int i = 0; i < na; i++) { const ZEnv& E = sl >= 2 ? act[i]->menvL[sl - 2] : sl == 0 ? act[i]->menv2 : act[i]->menv3; S.menv[sl][i][0] = E.monX(O); S.menv[sl][i][1] = E.v; S.menv[sl][i][2] = E.st == 6 ? 1 : 0; } continue; }
            S.lfoOn[sl] = true;
            int len = 1; double off = 0; bool once = false; int mode;
            if (kind == SK_LFO) { const Ph& L = slotLfo(P0, sl); off = L.offset; once = L.once; mode = L.mode; }
            else { const Seq& Q = slotSeq(P0, sl, kind); const int sz = int(T.steps[size_t(Q.steps)].size()); len = std::max(1, std::min(sz ? sz : 1, int(Q.len) ? int(Q.len) : (sz ? sz : 1))); mode = Q.mode; }
            auto f = [&](const PhState& st) { return kind == SK_LFO ? ((once && st.done) ? 0.999 : zFrac(st.tot + off)) : std::fmod(std::fmod(st.tot, double(len)) + len, double(len)) / len; };
            if (mode == PH_RUN) { S.nlfo[sl] = 1; S.lfoPh[sl][0] = f(sl >= 2 ? glfo[sl - 2] : glfoE[sl]); }
            else { S.nlfo[sl] = na; for (int i = 0; i < na; i++) S.lfoPh[sl][i] = f(sl >= 2 ? act[i]->lfo[sl - 2] : act[i]->lfoE[sl]); }
        }
        const double pbr0 = P0.pbRange;
        for (int i = 0; i < na; i++) { int c = 0; S.snd[i][c++] = zTune(T.tuning, act[i]->pitch) + pbS * pbr0; S.snd[i][c++] = act[i]->env.v; for (int u = 0; u < act[i]->nsndU && c < 10; u++) S.snd[i][c++] = zTune(T.tuning, act[i]->pitch + act[i]->sndU[u]) + pbS * pbr0; S.nsnd[i] = c; }
        statusSeq.fetch_add(1, std::memory_order_release);
        bassNote = -1; for (auto& l : led) l = 0; for (int k = 0; k < 6; k++) mtr[k] = 0;
    }
};

} // namespace zc
