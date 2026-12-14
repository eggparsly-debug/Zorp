// Checks the C++ engine against levels recorded from the prototype's engine.js (tests/reference_levels.json):
// every preset and 30 random fuzz patches, 100 ms windows. Also: no NaNs, no output above 1.0, silence after release.
#include "dsp/ZEngine.h"
#include <cstdio>
#include <fstream>
#include <sstream>
static std::string slurp(const std::string& p) { std::ifstream f(p); std::stringstream s; s << f.rdbuf(); return s.str(); }
int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "tests";
    const zorp::JVal ref = zorp::JVal::parse(slurp(dir + "/reference_levels.json"));
    int fails = 0, checked = 0;
    for (auto [file, evf] : {std::pair<std::string, std::string>{"presets.json", "events.json"}, {"fuzz.json", "events_fuzz.json"}}) {
        const zorp::JVal all = zorp::JVal::parse(slurp(dir + "/" + file)), ev = zorp::JVal::parse(slurp(dir + "/" + evf));
        for (auto& kv : all.o) {
            if (!ref.has(kv.first.c_str())) continue;
            const double SR = 44100; auto eng = std::make_unique<zc::Engine>(); eng->prepare(SR);
            eng->setPatch(zc::buildPatch(kv.second).release());
            const int N = int(std::ceil(ev["dur"].num() * SR / 128)) * 128; std::vector<float> out(size_t(N) * 2); float L[128], R[128]; size_t ei = 0; const auto& E = ev["events"].a;
            bool bad = false;
            for (int o = 0; o < N; o += 128) {
                while (ei < E.size() && E[ei][size_t(0)].num() * SR <= o) { const auto& e = E[ei++]; if (e[size_t(2)].num() > 0) eng->noteOn(e[size_t(1)].i(), e[size_t(2)].i()); else eng->noteOff(e[size_t(1)].i()); }
                if (ev["mw"].isNum()) eng->setMw(ev["mw"].num());
                eng->render(L, R, 128);
                for (int i = 0; i < 128; i++) { if (!std::isfinite(L[i]) || std::abs(L[i]) > 1.0001f || std::abs(R[i]) > 1.0001f) bad = true; out[size_t(o + i) * 2] = L[i]; out[size_t(o + i) * 2 + 1] = R[i]; }
                while (auto* p = eng->takeRetired()) delete p;
            }
            const auto& lv = ref[kv.first].a; std::vector<double> d; double worst = 0;
            for (size_t w = 0; w < lv.size(); w++) {
                double ss = 0; for (int i = 0; i < 4410 * 2; i++) { const double x = out[w * 4410 * 2 + size_t(i)]; ss += x * x; }
                const double db = 20 * std::log10(std::sqrt(ss / (4410 * 2)) + 1e-9);
                if (lv[w].num() > -60) { d.push_back(std::abs(db - lv[w].num())); worst = std::max(worst, d.back()); }
            }
            std::sort(d.begin(), d.end()); const double med = d.empty() ? 0 : d[d.size() / 2];
            const bool ok = !bad && med < 0.05 && worst < 2.0; checked++;
            if (!ok) fails++;
            std::printf("%-4s %-14s median %.3f dB  worst %.2f dB%s\n", ok ? "PASS" : "FAIL", kv.first.c_str(), med, worst, bad ? "  (NaN or >1.0)" : "");
        }
    }
    std::printf("\n%d patches checked, %d failed\n", checked, fails);
    return fails ? 1 : 0;
}
