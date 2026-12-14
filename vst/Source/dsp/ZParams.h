// Zorp patch tree in C++: the same shape as the page's P object. Scalars live in Params (plain data, copied per voice
// per block for modulation, like zApplyMods' copies); arrays (curve points, steps, cards, routes) live in Patch.
// One visit() per struct drives both the JSON loader and the path registry (so 'f1.cutoff' finds &P.f[0].cutoff).
#pragma once
#include "ZCore.h"
#include "ZJson.h"
#include <memory>
#include <unordered_map>

namespace zc {

using zorp::JVal;

// ---- enums (the strings the page uses, in order) ----
struct ETab { const char* const* names; int count; int def; };
#define ZENUM(name, def, ...) static const char* const name##_N[] = {__VA_ARGS__}; static const ETab name = {name##_N, int(sizeof(name##_N) / sizeof(name##_N[0])), def};
ZENUM(E_KIND, 0, "curve", "rnd_smooth", "rnd_step")
ZENUM(E_RATEMODE, 0, "x", "hz", "sync")
ZENUM(E_PHMODE, 0, "trigger", "run", "hitrun")
ZENUM(E_DMODE, 0, "one", "pp")
ZENUM(E_DRETRIG, 0, "note", "change")
ZENUM(E_SRC, -1, "env1", "env2", "env3", "lfo1", "lfo2", "lfo3", "m1", "m2", "m3", "m4", "vel", "key", "mw", "pb")
ZENUM(E_SLOTKIND, 0, "env", "lfo", "seq", "arp")
ZENUM(E_OSCMODE, 0, "shape", "sample")
ZENUM(E_TRIG, 0, "hit", "hitrun")
ZENUM(E_WARP, 0, "none", "drive", "fold", "asym", "rect", "crush", "bend", "sync", "squeeze", "mirror", "tilt", "oddeven", "formant", "smear", "stretch", "comb", "disperse")
ZENUM(E_UNISTYLE, 0, "unison", "custom", "octaves", "power", "fifths", "fourths", "harm", "odd", "major", "minor", "sus2", "sus4", "maj7", "min7", "dom7")
ZENUM(E_UNISNAP, 0, "follow", "adjust")
ZENUM(E_XTYPE, 0, "cross", "vocode", "max", "mean", "sum", "diff", "ileave", "xmorph", "resize", "fm", "sync", "ring", "impose", "cycles")
ZENUM(E_XSRC, 0, "auto", "osc1", "osc2", "pure", "sub", "noise")
ZENUM(E_PUREMODE, 0, "glide", "tape")
ZENUM(E_MORPH, 0, "none", "freeze", "blur", "trace", "arp", "accu", "exag", "layers", "shift", "stretch", "lock", "tune", "elastic", "stutter", "drunk", "shuffle", "weave", "tshape", "tswap", "grain")
ZENUM(E_FTYPE, 0, "svf", "ladder", "diode", "ms20", "odd", "even", "nth", "comb", "tilt", "spread", "formant")
ZENUM(E_FWARP, 0, "none", "split", "ripple", "tilt", "mirror", "fold", "asym", "rect", "crush", "grit", "fm", "ping", "follow", "drift", "stretch", "breath", "nasal", "round", "rhotic", "pharyng", "creak", "jitter")
ZENUM(E_NCOLOR, 1, "white", "pink", "brown", "blue")
ZENUM(E_PLAYMODE, 0, "poly", "mono", "legato")
ZENUM(E_PRIO, 0, "last", "low", "high")
ZENUM(E_GLIDEMODE, 0, "always", "legato")
ZENUM(E_FXORDER, 0, "fx", "filt")
ZENUM(E_CYC, 4, "multiply", "divide", "harmonic", "telescope", "repeat", "omit", "shuffle", "fractal")
ZENUM(E_CHAR, 1, "metal", "overdrive", "fuzz", "bass", "tape", "destroy")
ZENUM(E_CAB, 1, "combo", "4x12", "bright", "dark")
ZENUM(E_REVMODE, 0, "reverb", "chorus")
ZENUM(E_FLGMODE, 0, "flanger", "phaser")
#undef ZENUM
enum { SRC_ENV1 = 0, SRC_ENV2, SRC_ENV3, SRC_LFO1, SRC_LFO2, SRC_LFO3, SRC_M1, SRC_M2, SRC_M3, SRC_M4, SRC_VEL, SRC_KEY, SRC_MW, SRC_PB, NSRC };
enum { SK_ENV = 0, SK_LFO, SK_SEQ, SK_ARP };
enum { PH_TRIG = 0, PH_RUN, PH_HITRUN };
enum { FT_SVF = 0, FT_LADDER, FT_DIODE, FT_MS20, FT_ODD, FT_EVEN, FT_NTH, FT_COMB, FT_TILT, FT_SPREAD, FT_FORMANT };
enum { FW_NONE = 0, FW_SPLIT, FW_RIPPLE, FW_TILT, FW_MIRROR, FW_FOLD, FW_ASYM, FW_RECT, FW_CRUSH, FW_GRIT, FW_FM, FW_PING, FW_FOLLOW, FW_DRIFT, FW_STRETCH, FW_BREATH, FW_NASAL, FW_ROUND, FW_RHOTIC, FW_PHARYNG, FW_CREAK, FW_JITTER };
enum { MO_NONE = 0, MO_FREEZE, MO_BLUR, MO_TRACE, MO_ARP, MO_ACCU, MO_EXAG, MO_LAYERS, MO_SHIFT, MO_STRETCH, MO_LOCK, MO_TUNE, MO_ELASTIC, MO_STUTTER, MO_DRUNK, MO_SHUFFLE, MO_WEAVE, MO_TSHAPE, MO_TSWAP, MO_GRAIN };
inline double syncBeats(const std::string& s) {
    static const std::map<std::string, double> M = {{"1/16", 0.25}, {"1/8", 0.5}, {"1/4", 1}, {"1/2", 2}, {"1/1", 4}, {"2/1", 8}, {"4/1", 16}, {"8/1", 32}};
    auto it = M.find(s); return it == M.end() ? 0 : it->second;   // 0 = unknown (callers fall back like `|| 4`)
}

// ---- structs ----
struct Ph {   // a playhead or an LFO (same object in the page)
    int kind = 0, rateMode = 0, mode = 0, dmode = 0, dretrig = 0, drive = -1;
    double rate = 1, sync = 4, offset = 0, start = 0, end = 1, dlen = 0, grid = 8;
    bool once = false;
    int tab = -1, chips = -1, drc = -1;   // → Patch side data
    template <class V> void visit(V& v) {
        v.e("kind", kind, E_KIND); v.e("rateMode", rateMode, E_RATEMODE); v.e("mode", mode, E_PHMODE); v.e("dmode", dmode, E_DMODE); v.e("dretrig", dretrig, E_DRETRIG); v.e("drive", drive, E_SRC);
        v.n("rate", rate); v.sync("sync", sync); v.n("offset", offset); v.n("start", start); v.n("end", end); v.n("dlen", dlen); v.n("grid", grid); v.b("once", once);
        v.phSide(*this);
    }
};
struct Seq {   // step sequencer / arpeggiator slot
    int rateMode = 2, mode = 0; double rate = 4, sync = 0.25, smooth = 0, len = 16, lo = -12, start = 0, end = 1; bool once = false, pure = false; int steps = -1;
    template <class V> void visit(V& v) {
        v.e("rateMode", rateMode, E_RATEMODE); v.e("mode", mode, E_PHMODE); v.n("rate", rate); v.sync("sync", sync); v.n("smooth", smooth); v.n("len", len); v.n("lo", lo);
        v.b("once", once); v.b("pure", pure); v.steps(steps);
    }
};
struct EnvX : EnvP { template <class V> void visit(V& v) { v.n("dl", dl); v.n("a", a); v.n("h", h); v.n("d", d); v.n("s", s); v.n("r", r); v.n("ac", ac); v.n("dc", dc); v.n("rc", rc); v.e("retrig", retrig, E_SRC); } };
struct Slot { int kind = 0; EnvX env; Ph lfo; Seq seq, arp; template <class V> void visit(V& v) { v.e("kind", kind, E_SLOTKIND); v.sub("env", env); v.sub("lfo", lfo); v.sub("seq", seq); v.sub("arp", arp); } };
struct XLane { bool on = false; int type = 0, src = 0; double a = 0.5, b = 0.5; template <class V> void visit(V& v) { v.b("on", on); v.e("type", type, E_XTYPE); v.e("src", src, E_XSRC); v.n("a", a); v.n("b", b); } };
struct Uni { double voices = 1, detune = 0.3, spread = 0.6; int style = 0, snap = 0, custom = -1; template <class V> void visit(V& v) { v.n("voices", voices); v.n("detune", detune); v.n("spread", spread); v.e("style", style, E_UNISTYLE); v.e("snap", snap, E_UNISNAP); v.custom(custom); } };
struct Osc {
    bool on = false, preserve = true, srcOnly = false; int mode = 0, sample = -1, trig = 0, warp = 0, warp2 = 0, line = -1;
    double level = 0.8, pan = 0, oct = 0, semi = 0, fine = 0, formant = 0, tone = 1, noise = 1, trans = 1, warpAmt = 0.5, warpAmt2 = 0.5;
    Uni uni; Ph ph; XLane x, x2;
    template <class V> void visit(V& v) {
        v.b("on", on); v.b("preserve", preserve); v.b("srcOnly", srcOnly); v.e("mode", mode, E_OSCMODE); v.smp("sample", sample); v.e("trig", trig, E_TRIG);
        v.e("warp", warp, E_WARP); v.e("warp2", warp2, E_WARP);
        v.n("level", level); v.n("pan", pan); v.n("oct", oct); v.n("semi", semi); v.n("fine", fine); v.n("formant", formant); v.n("tone", tone); v.n("noise", noise); v.n("trans", trans);
        v.n("warpAmt", warpAmt); v.n("warpAmt2", warpAmt2); v.sub("uni", uni); v.sub("ph", ph); v.sub("x", x); v.sub("x2", x2); v.line(line);
    }
};
struct Morph { int type = 0, smp = -1; double a = 0.5, b = 0.5; template <class V> void visit(V& v) { v.e("type", type, E_MORPH); v.smp("smp", smp); v.n("a", a); v.n("b", b); } };
struct Pure {
    bool on = false, srcOnly = false; int sample = -1, mode = 0, trig = 0; double level = 0.8, pan = 0; Ph ph; Morph morph, morph2; XLane x, x2;
    template <class V> void visit(V& v) { v.b("on", on); v.b("srcOnly", srcOnly); v.smp("sample", sample); v.e("mode", mode, E_PUREMODE); v.e("trig", trig, E_TRIG); v.n("level", level); v.n("pan", pan); v.sub("ph", ph); v.sub("morph", morph); v.sub("morph2", morph2); v.sub("x", x); v.sub("x2", x2); }
};
struct Sub { bool on = false, srcOnly = false; double level = 0.5, oct = 1, round = 0; template <class V> void visit(V& v) { v.b("on", on); v.b("srcOnly", srcOnly); v.n("level", level); v.n("oct", oct); v.n("round", round); } };
struct Noise { bool on = false, srcOnly = false; int color = 1, trig = 0; double level = 0.5, tone = 0, width = 0.5, track = 0; template <class V> void visit(V& v) { v.b("on", on); v.b("srcOnly", srcOnly); v.e("color", color, E_NCOLOR); v.e("trig", trig, E_TRIG); v.n("level", level); v.n("tone", tone); v.n("width", width); v.n("track", track); } };
struct Guard { bool smooth = true, monobass = true, limiter = true, basslock = false, eco = false; template <class V> void visit(V& v) { v.b("smooth", smooth); v.b("monobass", monobass); v.b("limiter", limiter); v.b("basslock", basslock); v.b("eco", eco); } };
struct Play { double voices = 8, glide = 0, slope = 0.5, velAmp = 0.4; int mode = 0, prio = 0, glideMode = 0; bool hasVelAmp = true; template <class V> void visit(V& v) { v.n("voices", voices); v.n("glide", glide); v.n("slope", slope); v.n("velAmp", velAmp); v.e("mode", mode, E_PLAYMODE); v.e("prio", prio, E_PRIO); v.e("glideMode", glideMode, E_GLIDEMODE); } };
struct Route { bool osc1 = false, osc2 = false, pure = false, sub = false, noise = false; template <class V> void visit(V& v) { v.b("osc1", osc1); v.b("osc2", osc2); v.b("pure", pure); v.b("sub", sub); v.b("noise", noise); } bool get(int k) const { return k == 0 ? osc1 : k == 1 ? osc2 : k == 2 ? pure : k == 3 ? sub : noise; } };
struct Filt {
    bool on = false, prev = true; int type = 0, warp = 0; double cutoff = 2000, res = 0.2, drive = 0, morph = 0, key = 0, mix = 1, n = 3, ratio = 1, vf = 0.3, vo = 0.5, size = 0, wamt = 0.5; Route in;
    template <class V> void visit(V& v) { v.b("on", on); v.b("prev", prev); v.e("type", type, E_FTYPE); v.e("warp", warp, E_FWARP); v.n("cutoff", cutoff); v.n("res", res); v.n("drive", drive); v.n("morph", morph); v.n("key", key); v.n("mix", mix); v.n("n", n); v.n("ratio", ratio); v.n("vf", vf); v.n("vo", vo); v.n("size", size); v.n("wamt", wamt); v.sub("in", in); }
};
struct Macro { double v = 0, min = 0, max = 1; template <class V> void visit(V& vv) { vv.n("v", v); vv.n("min", min); vv.n("max", max); } };
struct Comp {
    bool on = false; double mix = 1, att = 0.01, rel = 0.15, x1 = 200, x2 = 3000, g[3] = {1, 1, 1}, th[3] = {-18, -18, -18}, rh[3] = {0.4, 0.4, 0.4}, tl[3] = {-42, -42, -42}, rl[3] = {0.25, 0.25, 0.25};
    template <class V> void visit(V& v) {
        v.b("on", on); v.n("mix", mix); v.n("att", att); v.n("rel", rel); v.n("x1", x1); v.n("x2", x2);
        static const char* gn[] = {"g1", "g2", "g3"}; static const char* thn[] = {"th1", "th2", "th3"}; static const char* rhn[] = {"rh1", "rh2", "rh3"}; static const char* tln[] = {"tl1", "tl2", "tl3"}; static const char* rln[] = {"rl1", "rl2", "rl3"};
        for (int i = 0; i < 3; i++) { v.n(gn[i], g[i]); v.n(thn[i], th[i]); v.n(rhn[i], rh[i]); v.n(tln[i], tl[i]); v.n(rln[i], rl[i]); }
    }
};
struct XPre { bool on = false; double tight = 0.4, push = 0.25, pushF = 900; bool inO1 = true, inO2 = true, inPure = true; template <class V> void visit(V& v) { v.b("on", on); v.n("tight", tight); v.n("push", push); v.n("pushF", pushF); v.b("in.osc1", inO1); v.b("in.osc2", inO2); v.b("in.pure", inPure); } };
struct XCyc { bool on = false; int proc = 4; double n = 2, chaos = 0, mix = 1; template <class V> void visit(V& v) { v.b("on", on); v.e("proc", proc, E_CYC); v.n("n", n); v.n("chaos", chaos); v.n("mix", mix); } };
struct XDrv { bool on = false; int chr = 1; double drive = 0.5, stages = 2, vel = 0.3, gate = -90, level = 0; template <class V> void visit(V& v) { v.b("on", on); v.e("char", chr, E_CHAR); v.n("drive", drive); v.n("stages", stages); v.n("vel", vel); v.n("gate", gate); v.n("level", level); } };
struct XTone { bool on = false; double bass = 0, mid = 0, midF = 800, treble = 0; template <class V> void visit(V& v) { v.b("on", on); v.n("bass", bass); v.n("mid", mid); v.n("midF", midF); v.n("treble", treble); } };
struct XCab { bool on = false; int type = 1; double mic = 0; template <class V> void visit(V& v) { v.b("on", on); v.e("type", type, E_CAB); v.n("mic", mic); } };
struct XBlend { bool on = false; double blend = 0, glue = 0, out = 0; template <class V> void visit(V& v) { v.b("on", on); v.n("blend", blend); v.n("glue", glue); v.n("out", out); } };
struct XDly { bool on = false, sync = true, dotted = false, ping = true; double time = 0.3, div = 1, fb = 0.35, tone = 6000, mix = 0.25; template <class V> void visit(V& v) { v.b("on", on); v.b("sync", sync); v.b("dotted", dotted); v.b("ping", ping); v.n("time", time); v.sync("div", div); v.n("fb", fb); v.n("tone", tone); v.n("mix", mix); } };
struct XRev { bool on = false; int mode = 0; double size = 0.6, decay = 0.55, damp = 0.4, pre = 0.02, width = 1, mix = 0.22, rate = 0.6, depth = 0.5; template <class V> void visit(V& v) { v.b("on", on); v.e("mode", mode, E_REVMODE); v.n("size", size); v.n("decay", decay); v.n("damp", damp); v.n("pre", pre); v.n("width", width); v.n("mix", mix); v.n("rate", rate); v.n("depth", depth); } };
struct XFlg { bool on = false; int mode = 0; double rate = 0.25, depth = 0.6, delay = 0.3, fb = 0.7, mix = 0.5, stages = 6, center = 800; template <class V> void visit(V& v) { v.b("on", on); v.e("mode", mode, E_FLGMODE); v.n("rate", rate); v.n("depth", depth); v.n("delay", delay); v.n("fb", fb); v.n("mix", mix); v.n("stages", stages); v.n("center", center); } };
struct MEq { bool on = true; double low = 0, lowF = 120, mid = 0, midF = 1000, midQ = 0.7, high = 0, highF = 6000, width = 1; template <class V> void visit(V& v) { v.b("on", on); v.n("low", low); v.n("lowF", lowF); v.n("mid", mid); v.n("midF", midF); v.n("midQ", midQ); v.n("high", high); v.n("highF", highF); v.n("width", width); } };

struct Params {
    double master = 0.8, bpm = 120, velSens = 0.4, velCurve = 0, keyC = 60, keyR = 48, mwSmooth = 0.03, pbRange = 2;
    bool pbScale = false, kbLock = false; int fxOrder = 0;
    EnvX env, env2, env3; Ph lfo1, lfo2, lfo3; Macro macros[4]; Play play; Comp comp;
    XPre xpre; XCyc xcyc; XDrv xdrv; XTone xtone; XCab xcab; XBlend xblend; XDly xdly; XRev xrev; XFlg xflg;
    bool inv[NSRC] = {}; Scale scale; Osc osc1, osc2; Sub sub; Pure pure; Guard guard; Noise noise;
    Slot mk[5]; MEq meq; Filt f[6];
    template <class V> void visit(V& v) {
        v.n("master", master); v.n("bpm", bpm); v.n("velSens", velSens); v.n("velCurve", velCurve); v.n("keyC", keyC); v.n("keyR", keyR); v.n("mwSmooth", mwSmooth); v.n("pbRange", pbRange);
        v.b("pbScale", pbScale); v.b("kbLock", kbLock); v.e("fxOrder", fxOrder, E_FXORDER);
        v.sub("env", env); v.sub("env2", env2); v.sub("env3", env3); v.sub("lfo1", lfo1); v.sub("lfo2", lfo2); v.sub("lfo3", lfo3);
        static const char* mn[] = {"macros.0", "macros.1", "macros.2", "macros.3"}; for (int i = 0; i < 4; i++) v.sub(mn[i], macros[i]);
        v.sub("play", play); v.sub("comp", comp);
        v.sub("xpre", xpre); v.sub("xcyc", xcyc); v.sub("xdrv", xdrv); v.sub("xtone", xtone); v.sub("xcab", xcab); v.sub("xblend", xblend); v.sub("xdly", xdly); v.sub("xrev", xrev); v.sub("xflg", xflg);
        for (int s = 0; s < NSRC; s++) { const std::string k = std::string("inv.") + E_SRC.names[s]; v.b(k.c_str(), inv[s]); }
        v.scale(scale);
        v.sub("osc1", osc1); v.sub("osc2", osc2); v.sub("sub", sub); v.sub("pure", pure); v.sub("guard", guard); v.sub("noise", noise);
        static const char* sn[] = {"mk.env2", "mk.env3", "mk.lfo1", "mk.lfo2", "mk.lfo3"}; for (int i = 0; i < 5; i++) v.sub(sn[i], mk[i]);
        v.sub("meq", meq);
        static const char* fn[] = {"f1", "f2", "f3", "f4", "f5", "f6"}; for (int i = 0; i < 6; i++) v.sub(fn[i], f[i]);
    }
    Osc& osc(int i) { return i ? osc2 : osc1; }
    const Osc& osc(int i) const { return i ? osc2 : osc1; }
};
// slot s (0..4 = env2 env3 lfo1 lfo2 lfo3): kind, and the object for that kind (P.env2 / P.lfo1 for the default kind)
inline int slotKind(const Params& P, int s) { return P.mk[s].kind; }

// ---- side data + modulation routes ----
struct Sample;
struct Mod { int src = -1, via = -1, rc = -1; double amt = 0; bool bi = false, rev = false; double rp = 0.5, re = 0; Spec spec; bool valid = false; };
struct ModGroup { size_t off = 0; bool semi = false; std::vector<Mod> conns; };
struct Patch {
    Params P;
    std::vector<LfoTab> tabs;
    std::vector<std::vector<std::pair<double, double>>> chips;   // [{v,pos}]
    std::vector<Pts> curves;                                     // response curves (rc / drc)
    std::vector<std::vector<double>> steps;                      // seq / arp steps (NaN = empty)
    std::vector<std::vector<double>> customs;                    // unison custom intervals
    std::vector<Line> lines;                                     // osc shape lines
    std::vector<std::string> sampleNames;
    std::map<std::string, Card> userCards;
    std::vector<std::shared_ptr<const Sample>> samples;   // resolved sampleNames (null = not loaded yet)
    Tuning tuning;
    std::vector<ModGroup> groups;
    bool fxVoice = false;
    std::string lineKey[2];
    int sampleId(const std::string& s) { for (size_t i = 0; i < sampleNames.size(); i++) if (sampleNames[i] == s) return int(i); sampleNames.push_back(s); return int(sampleNames.size() - 1); }
};

// ---- the loader visitor ----
struct Loader {
    const JVal* o; Patch& pt; std::string pre;
    const JVal& g(const char* k) const { const char* dot = std::strchr(k, '.'); if (!dot) return (*o)[k]; return o->at(k); }
    void n(const char* k, double& x) { const JVal& v = g(k); if (v.isNum() && std::isfinite(v.n)) x = v.n; }
    void b(const char* k, bool& x) { const JVal& v = g(k); if (!v.isNull()) x = v.truthy(); }
    void e(const char* k, int& x, const ETab& t) {
        const JVal& v = g(k); if (!v.isStr()) { if (v.isNull() || (v.t == JVal::Bool && !v.b)) { if (&t == &E_SRC) x = -1; } return; }
        x = t.def; for (int i = 0; i < t.count; i++) if (v.s == t.names[i]) { x = i; break; }
    }
    void sync(const char* k, double& x) { const JVal& v = g(k); if (v.isStr()) x = syncBeats(v.s); }
    void smp(const char* k, int& x) { const JVal& v = g(k); x = v.isStr() && !v.s.empty() ? pt.sampleId(v.s) : -1; }
    template <class S> void sub(const char* k, S& s) { const JVal& v = g(k); if (!v.isObj()) return; Loader L{&v, pt, pre + k + "."}; s.visit(L); }
    void phSide(Ph& p) {
        if (p.kind == 0) { Pts pts; for (auto& q : (*o)["points"].a) pts.push_back({q[size_t(0)].num(), q[size_t(1)].num(), q[size_t(2)].num()}); LfoTab t; zBuildLfo(pts, t); pt.tabs.push_back(t); p.tab = int(pt.tabs.size() - 1); }
        const JVal& ch = (*o)["chips"]; if (ch.isArr() && ch.size()) { std::vector<std::pair<double, double>> c; for (auto& q : ch.a) c.push_back({q["v"].num(), q["pos"].num()}); pt.chips.push_back(c); p.chips = int(pt.chips.size() - 1); }
        const JVal& dr = (*o)["drc"]; if (dr.isArr() && dr.size() >= 2) { Pts c; for (auto& q : dr.a) c.push_back({q[size_t(0)].num(), q[size_t(1)].num(), 0}); pt.curves.push_back(c); p.drc = int(pt.curves.size() - 1); }
    }
    void steps(int& id) { const JVal& s = (*o)["steps"]; std::vector<double> v; for (auto& q : s.a) v.push_back(q.isNum() ? q.n : std::nan("")); pt.steps.push_back(v); id = int(pt.steps.size() - 1); }
    void custom(int& id) { const JVal& s = (*o)["custom"]; if (!s.isArr() || !s.size()) return; std::vector<double> v; for (auto& q : s.a) v.push_back(q.num()); pt.customs.push_back(v); id = int(pt.customs.size() - 1); }
    void line(int& id) {
        Line L; const JVal& c = (*o)["cards"]; const JVal& gp = (*o)["gaps"];
        if (c.isArr() && c.size()) { L.cards.clear(); for (auto& q : c.a) L.cards.push_back(q.str("sine")); }
        if (gp.isArr()) { L.gaps.clear(); for (auto& q : gp.a) L.gaps.push_back(q.str("spectral")); }
        pt.lines.push_back(L); id = int(pt.lines.size() - 1);
    }
    void scale(Scale& s) { const JVal& v = (*o)["scale"]; if (!v.isObj()) return; s.on = v["on"].truthy(); s.root = v["root"].i(0); const JVal& st = v["steps"]; if (st.isArr()) for (int i = 0; i < 12; i++) s.steps[i] = st[size_t(i)].truthy(); }
};

// ---- the path registry visitor (byte offsets of every number in Params) ----
struct Registry {
    std::unordered_map<std::string, size_t> off; const char* base; std::string pre;
    void n(const char* k, double& x) { off[pre + k] = size_t(reinterpret_cast<const char*>(&x) - base); }
    void b(const char*, bool&) {} void e(const char*, int&, const ETab&) {} void sync(const char*, double&) {} void smp(const char*, int&) {}
    template <class S> void sub(const char* k, S& s) { Registry R{{}, base, pre + k + "."}; s.visit(R); for (auto& kv : R.off) off.insert(kv); }
    void phSide(Ph&) {} void steps(int&) {} void custom(int&) {} void line(int&) {} void scale(Scale&) {}
};
inline const std::unordered_map<std::string, size_t>& registry() {
    static const std::unordered_map<std::string, size_t> R = [] { static Params P; Registry r{{}, reinterpret_cast<const char*>(&P), ""}; P.visit(r); return r.off; }();
    return R;
}

// build a Patch from the page's P (message thread)
inline std::unique_ptr<Patch> buildPatch(const JVal& J, const JVal* cards = nullptr) {
    auto pt = std::make_unique<Patch>();
    if (cards && cards->isObj()) for (auto& kv : cards->o) {   // saved / baked shape cards {id: {name, m: [...], p: [...]}}
        std::vector<double> m, ph; for (auto& x : kv.second["m"].a) m.push_back(x.num()); for (auto& x : kv.second["p"].a) ph.push_back(x.num());
        pt->userCards[kv.first] = CardBank::userCard(m, ph);
    }
    Params& P = pt->P;
    // defaults the page's initParams() gives (kinds of the mod slots, the slot objects)
    for (int i = 0; i < 5; i++) { P.mk[i].kind = i < 2 ? SK_ENV : SK_LFO; P.mk[i].env.a = 0.1; P.mk[i].env.d = 0.6; P.mk[i].env.s = 0.4; P.mk[i].env.r = 0.5; P.mk[i].lfo.rateMode = 1; P.mk[i].lfo.rate = 1; P.mk[i].arp.len = 8; P.mk[i].arp.rate = 8; }
    P.lfo1.rateMode = P.lfo2.rateMode = P.lfo3.rateMode = 1; P.lfo1.rate = 2; P.lfo2.rate = 0.5; P.lfo3.rate = 4; P.lfo2.mode = PH_RUN;
    Loader L{&J, *pt, ""}; P.visit(L);
    // slots that were never sent keep a working object (curve tables, steps)
    auto ensure = [&](Ph& p) { if (p.kind == 0 && p.tab < 0) { LfoTab t; zBuildLfo({}, t); pt->tabs.push_back(t); p.tab = int(pt->tabs.size() - 1); } };
    for (Ph* p : {&P.lfo1, &P.lfo2, &P.lfo3, &P.osc1.ph, &P.osc2.ph, &P.pure.ph}) ensure(*p);
    for (auto& s : P.mk) { ensure(s.lfo); if (s.seq.steps < 0) { pt->steps.push_back({1, 0.15, 0.6, 0.15, 0.85, 0.15, 0.4, 0.15, 1, 0.15, 0.6, 0.3, 0.85, 0.15, 0.4, 0.7}); s.seq.steps = int(pt->steps.size() - 1); } if (s.arp.steps < 0) { pt->steps.push_back({0, 7, 12, 7, 0, 7, 12, 15}); s.arp.steps = int(pt->steps.size() - 1); } }
    if (P.osc1.line < 0) { pt->lines.push_back({}); P.osc1.line = int(pt->lines.size() - 1); }
    if (P.osc2.line < 0) { pt->lines.push_back({}); P.osc2.line = int(pt->lines.size() - 1); }
    for (int k = 0; k < 2; k++) { const Line& Ln = pt->lines[size_t(P.osc(k).line)]; std::string s; for (auto& c : Ln.cards) { s += c + ","; auto u = pt->userCards.find(c); if (u != pt->userCards.end()) { char b[48]; std::snprintf(b, sizeof b, "%.9g:%.9g,", double(u->second.m[1]), double(u->second.m[2])); s += b; } } s += "/"; for (auto& g : Ln.gaps) s += g + ","; pt->lineKey[k] = s; }
    // tuning
    { const JVal& T = J["tuning"]; pt->tuning.on = T["on"].truthy(); pt->tuning.base = T["base"].num(60); for (auto& c : T["cents"].a) pt->tuning.cents.push_back(c.num()); }
    // routes, grouped by path
    const auto& R = registry();
    std::map<std::string, size_t> gi;
    for (auto& m : J["mods"].a) {
        const std::string path = m["path"].str(); auto it = R.find(path); if (it == R.end()) continue;
        Mod c; int src = -1; for (int s = 0; s < NSRC; s++) if (m["src"].str() == E_SRC.names[s]) src = s;
        if (src < 0) continue;
        c.src = src; c.amt = m["amt"].num(std::nan("")); c.bi = m["bi"].truthy(); c.rev = m["rev"].truthy(); c.rp = m["rp"].num(0.5); c.re = m["re"].num(0);
        c.spec.min = m["min"].num(std::nan("")); c.spec.max = m["max"].num(std::nan("")); c.spec.step = m["step"].num(0);
        const std::string cu = m["curve"].str("lin"); c.spec.curve = cu == "log" ? C_LOG : cu == "sq" ? C_SQ : C_LIN;
        const std::string via = m["via"].str(); if (!via.empty()) { c.via = -2; for (int s = 0; s < NSRC; s++) if (via == E_SRC.names[s]) c.via = s; }
        const JVal& rc = m["rc"]; if (rc.isArr() && rc.size() >= 2) { Pts p; for (auto& q : rc.a) p.push_back({q[size_t(0)].num(), q[size_t(1)].num(), 0}); pt->curves.push_back(p); c.rc = int(pt->curves.size() - 1); }
        c.valid = (c.spec.max > c.spec.min) && std::isfinite(c.amt);
        auto g = gi.find(path);
        if (g == gi.end()) { ModGroup mg; mg.off = it->second; mg.semi = path.size() > 5 && path.compare(path.size() - 5, 5, ".semi") == 0; pt->groups.push_back(mg); gi[path] = pt->groups.size() - 1; g = gi.find(path); }
        pt->groups[g->second].conns.push_back(c);
        // FX on the mix follow the newest voice when a per-voice source modulates them
        static const char* GT[] = {"xblend", "xdly", "xrev", "xflg", "comp", "meq", "master"};
        if (src <= SRC_LFO3 || src == SRC_VEL || src == SRC_KEY) for (auto* gt : GT) { const size_t l = std::strlen(gt); if (path.compare(0, l, gt) == 0 && (path.size() == l || !std::isalnum((unsigned char)path[l]))) pt->fxVoice = true; }
    }
    return pt;
}

// ---- modulation values for one voice (or the global ones) ----
struct Vals {
    double v[NSRC] = {}, st[NSRC] = {}, idx[NSRC] = {}; bool has[NSRC] = {}, hasSt[NSRC] = {}, hasIdx[NSRC] = {};
    double note = 60, velr = 0.8; bool hasNote = false;
    void set(int s, double x) { v[s] = x; has[s] = true; }
};
inline double zModShape(const Mod& c, double m) {
    double b = c.bi ? m * 2 - 1 : m, sg = 1;
    if (c.rev) {
        const double rp = std::min(0.98, std::max(0.02, c.rp)), re = c.re;
        if (c.bi) { sg = b < 0 ? -1 : 1; b = std::abs(b); }
        b = (b <= rp ? b / rp : 1 - (1 - re) * (b - rp) / (1 - rp)) * sg;
    }
    return c.amt * b;
}
// zApplyMods: Q = P0 with every modulated number offset in knob space
inline void zApplyMods(const Patch& pt, const Params& P0, const Vals& vals, Params& Q) {
    Q = P0;
    for (const auto& g : pt.groups) {
        double sum = 0, semi = 0; bool any = false;
        for (const auto& c : g.conns) {
            if (!vals.has[c.src] || !c.valid) continue; any = true;
            double m = vals.v[c.src]; if (c.rc >= 0) m = zRc(pt.curves[size_t(c.rc)], m);
            if (g.semi && vals.hasSt[c.src]) { if (c.amt) semi += c.amt > 0 ? vals.st[c.src] : -vals.st[c.src]; continue; }
            if (c.via != -1) { if (c.via < 0 || !vals.has[c.via]) continue; sum += zModShape(c, m) * vals.v[c.via]; } else sum += zModShape(c, m);
        }
        if (!any) continue;
        const double base = *reinterpret_cast<const double*>(reinterpret_cast<const char*>(&P0) + g.off);
        const Spec& sp = g.conns[0].spec;
        double nv = zFromU(zToU(base, sp) + sum, sp); if (semi) nv = std::max(-48.0, std::min(48.0, nv + semi));
        if (std::isfinite(nv)) *reinterpret_cast<double*>(reinterpret_cast<char*>(&Q) + g.off) = nv;
    }
}

} // namespace zc
