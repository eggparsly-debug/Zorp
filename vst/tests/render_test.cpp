// Offline checks for the C++ DSP core: tuning, distortion, level evenness, retrigger peaks, NaNs, ringing.
// Build: g++ -O2 -std=c++17 -I../Source render_test.cpp -o render_test && ./render_test
#include "dsp/ZorpDSP.h"
#include <cstdio>
#include <functional>

using namespace zorp;
static const double SR = 44100;

struct Ev { double t; int type; int note; float vel; };   // type 0 = on, 1 = off
static std::vector<float> render(Params P, std::vector<Ev> ev, double sec) {
    Engine e; e.P = P; e.prepare(SR, 128);
    const int N = int(sec * SR / 128) * 128; std::vector<float> out(N), r(128); size_t k = 0;
    for (int b = 0; b < N; b += 128) {
        while (k < ev.size() && ev[k].t * SR <= b) { if (ev[k].type == 0) e.noteOn(ev[k].note, ev[k].vel); else e.noteOff(ev[k].note); k++; }
        e.render(out.data() + b, r.data(), 128);
    }
    return out;
}
static double goertzel(const std::vector<float>& x, double f, int i0, int i1) {
    double c = 0, s = 0; const int N = i1 - i0;
    for (int i = i0; i < i1; i++) { const double w = TWO_PI * f * i / SR, h = 0.5 - 0.5 * std::cos(TWO_PI * (i - i0) / N); c += x[i] * h * std::cos(w); s += x[i] * h * std::sin(w); }
    return std::hypot(c, s);
}
int main() {
    int fails = 0; auto check = [&](bool ok, const char* what) { std::printf("  %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; };
    Params P;   // defaults = the "Sine bass" preset
    std::printf("== sine bass across the bass range\n");
    double lo = 1e9, hi = -1e9, worstThd = 0, worstCents = 0;
    for (int note : {28, 33, 40, 45, 52, 57}) {
        auto x = render(P, {{0, 0, note, 0.85f}}, 1.5);
        const double f = 440 * std::pow(2.0, (note - 12 - 69) / 12.0); const int i0 = int(0.4 * SR), i1 = int(1.4 * SR);
        double best = 0, bc = 0; for (int c = -20; c <= 20; c++) { const double a = goertzel(x, f * std::pow(2.0, c / 1200.0), i0, i1); if (a > best) { best = a; bc = c; } }
        double hx = 0; for (int h = 2; h <= 8; h++) hx += std::pow(goertzel(x, f * h, i0, i1), 2);
        double rms = 0; for (int i = i0; i < i1; i++) rms += x[i] * x[i]; rms = 10 * std::log10(rms / (i1 - i0));
        const double thd = 100 * std::sqrt(hx) / best; lo = std::min(lo, rms); hi = std::max(hi, rms); worstThd = std::max(worstThd, thd); worstCents = std::max(worstCents, std::abs(bc));
        std::printf("  note %d (%.1f Hz): %+.0f cents  THD %.3f%%  %.1f dB\n", note, f, bc, thd, rms);
    }
    check(worstCents <= 1, "in tune (±1 cent)"); check(worstThd < 0.5, "clean sine (THD < 0.5%)"); check(hi - lo < 1.0, "even level across the range (< 1 dB)");

    std::printf("== fast same-note repeats, poly vs mono (no stacking)\n");
    for (auto mode : {PlayMode::Poly, PlayMode::Mono}) {
        Params Q = P; Q.mode = mode; std::vector<Ev> ev; for (int i = 0; i < 12; i++) { ev.push_back({i * 0.12, 0, 33, 0.9f}); ev.push_back({i * 0.12 + 0.1, 1, 33, 0}); }
        auto x = render(Q, ev, 1.6); float pk = 0, step = 0; for (size_t i = 1; i < x.size(); i++) { pk = std::max(pk, std::abs(x[i])); step = std::max(step, std::abs(x[i] - x[i - 1])); }
        std::printf("  %s: peak %.3f, biggest sample step %.4f\n", mode == PlayMode::Poly ? "poly" : "mono", pk, step);
        check(pk < 0.9f, mode == PlayMode::Poly ? "poly repeats stay under the limiter" : "mono repeats stay under the limiter");
    }

    std::printf("== every shape × filter type: finite, bounded, no runaway ringing\n");
    bool okAll = true;
    for (float shape : {0.f, 0.3f, 0.5f, 0.75f, 1.f}) for (int ft = 0; ft < 4; ft++) for (float cut : {200.f, 4000.f, 16000.f}) {
        Params Q = P; Q.mode = PlayMode::Poly; Q.shape = shape; Q.filt.type = FType(ft); Q.filt.cutoff = cut; Q.filt.res = 0.8f; Q.filt.key = 0; Q.oscOct = 0;
        auto x = render(Q, {{0, 0, 48, 1}, {0, 0, 55, 1}, {0, 0, 64, 1}, {0.5, 1, 48, 0}, {0.5, 1, 55, 0}, {0.5, 1, 64, 0}}, 1.6);
        float pk = 0; bool fin = true; for (float s : x) { fin &= std::isfinite(s); pk = std::max(pk, std::abs(s)); }
        double tail = 0; for (size_t i = size_t(1.3 * SR); i < x.size(); i++) tail = std::max(tail, double(std::abs(x[i])));
        if (!fin || pk > 1.0f || tail > 1e-3) { okAll = false; std::printf("  shape %.2f type %d cut %.0f: finite %d peak %.2f tail %.5f\n", shape, ft, cut, fin, pk, tail); }
    }
    check(okAll, "all 60 combinations finite, ≤ 0 dBFS, silent after release");

    std::printf("== legato glide reaches the new note\n");
    { Params Q = P; Q.mode = PlayMode::Legato; Q.glide = 0.05f; auto x = render(Q, {{0, 0, 33, 1}, {0.4, 0, 45, 1}, {0.6, 1, 33, 0}}, 1.4);
      const double f = 440 * std::pow(2.0, (45 - 12 - 69) / 12.0); const double a = goertzel(x, f, int(0.8 * SR), int(1.3 * SR)), b = goertzel(x, f / 2, int(0.8 * SR), int(1.3 * SR));
      check(a > b * 10, "after the glide the pitch is the new note (single voice)"); }

    std::printf("\n%s (%d failed)\n", fails ? "SOME CHECKS FAILED" : "ALL CHECKS PASSED", fails);
    return fails ? 1 : 0;
}
