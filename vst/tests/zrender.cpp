// zrender presets.json "Preset name" events.json out.f32 — renders a patch with the C++ port (for comparing with engine.js)
#include "dsp/ZEngine.h"
#include <cstdio>
#include <fstream>
#include <sstream>
int main(int argc, char** argv) {
    if (argc < 5) { std::fprintf(stderr, "usage: zrender presets.json name events.json out.f32\n"); return 1; }
    auto slurp = [](const char* p) { std::ifstream f(p); std::stringstream s; s << f.rdbuf(); return s.str(); };
    bool ok = false; const zorp::JVal all = zorp::JVal::parse(slurp(argv[1]), &ok); if (!ok) { std::fprintf(stderr, "bad presets json\n"); return 1; }
    const zorp::JVal ev = zorp::JVal::parse(slurp(argv[3]), &ok); if (!ok) { std::fprintf(stderr, "bad events json\n"); return 1; }
    const double SR = 44100;
    auto eng = std::make_unique<zc::Engine>(); eng->prepare(SR);
    auto pt = zc::buildPatch(all[argv[2]]);
    zc::SampleLib lib;   // samples: argv[5] = folder of <id>.f32 (stereo interleaved, 44.1 kHz)
    if (argc > 5) for (auto& nm : pt->sampleNames) {
        std::ifstream f(std::string(argv[5]) + "/" + nm + ".f32", std::ios::binary | std::ios::ate); if (!f) continue;
        const size_t bytes = size_t(f.tellg()); f.seekg(0); std::vector<float> in(bytes / 4); f.read(reinterpret_cast<char*>(in.data()), std::streamsize(bytes));
        std::vector<float> L(in.size() / 2), R(in.size() / 2); bool same = true; for (size_t i = 0; i < L.size(); i++) { L[i] = in[2 * i]; R[i] = in[2 * i + 1]; if (same && std::abs(L[i] - R[i]) > 1e-6f) same = false; }
        lib[nm] = zc::zorpAnalyze(L, same ? L : R, SR);
    }
    zc::resolveSamples(*pt, lib);
    eng->setPatch(pt.release());
    const int N = int(std::ceil(ev["dur"].num() * SR / 128)) * 128;
    std::vector<float> out(size_t(N) * 2); float L[128], R[128]; size_t ei = 0; const auto& E = ev["events"].a;
    for (int o = 0; o < N; o += 128) {
        while (ei < E.size() && E[ei][size_t(0)].num() * SR <= o) { const auto& e = E[ei++]; if (e[size_t(2)].num() > 0) eng->noteOn(e[size_t(1)].i(), e[size_t(2)].i()); else eng->noteOff(e[size_t(1)].i()); }
        if (ev["mw"].isNum()) eng->setMw(ev["mw"].num());
        eng->render(L, R, 128);
        for (int i = 0; i < 128; i++) { out[size_t(o + i) * 2] = L[i]; out[size_t(o + i) * 2 + 1] = R[i]; }
        while (auto* p = eng->takeRetired()) delete p;
    }
    std::ofstream f(argv[4], std::ios::binary); f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size() * 4));
    return 0;
}
