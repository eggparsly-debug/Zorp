// Plugin processor round trip: page messages → sound, a sample sent by the page, host MIDI + macro automation,
// then save the project, reopen it in a new instance with no editor and check it sounds the same.
#include "PluginProcessor.h"
#include <cstdio>
#include <fstream>
#include <sstream>
using namespace juce;
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();
static int fails = 0;
static void check(bool ok, const char* what) { std::printf("  %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; }
static double renderRms(AudioProcessor& p, int note, int blocks, std::vector<float>* keep = nullptr) {
    AudioBuffer<float> buf(2, 256); double ss = 0; long cnt = 0;
    for (int b = 0; b < blocks; b++) {
        MidiBuffer mb; if (b == 0) mb.addEvent(MidiMessage::noteOn(1, note, uint8(100)), 0); if (b == blocks - 20) mb.addEvent(MidiMessage::noteOff(1, note), 0);
        buf.clear(); p.processBlock(buf, mb);
        for (int c = 0; c < 2; c++) for (int i = 0; i < 256; i++) { const float x = buf.getSample(c, i); ss += x * x; cnt++; if (keep && c == 0) keep->push_back(x); }
    }
    return std::sqrt(ss / cnt);
}
int main(int argc, char** argv) {
    ScopedJuceInitialiser_GUI gui;
    const String dir = argc > 1 ? argv[1] : "tests";
    auto presets = JSON::parse(File(dir + "/presets.json").loadFileAsString());
    std::unique_ptr<AudioProcessor> A(createPluginFilter()); auto& Z = dynamic_cast<ZorpProcessor&>(*A);
    A->prepareToPlay(48000, 256);
    std::printf("== Sine bass from the page\n");
    auto msg = [](const char* t, const var& key, const var& v) { auto* o = new DynamicObject(); o->setProperty("type", t); o->setProperty(key.toString(), v); return var(o); };
    Z.handleUiMessage(msg("params", "params", presets["Sine bass"]));
    const double r1 = renderRms(*A, 36, 200);
    check(r1 > 0.02 && r1 < 0.5, "a held bass note sounds");
    std::printf("== a sample sent by the page (PURE glide)\n");
    {   // a 1 s two-tone sample, as the page packs it (Float32 base64)
        std::vector<float> L(48000); for (int i = 0; i < 48000; i++) L[size_t(i)] = float(0.4 * std::sin(6.2831853 * 220 * i / 48000) + 0.2 * std::sin(6.2831853 * 660 * i / 48000));
        auto* ta = new DynamicObject(); ta->setProperty("__ta", "Float32Array"); ta->setProperty("b64", Base64::toBase64(L.data(), L.size() * 4));
        auto* o = new DynamicObject(); o->setProperty("type", "sample"); o->setProperty("id", "user1"); o->setProperty("name", "test tone"); o->setProperty("sr", 48000.0); o->setProperty("L", var(ta)); o->setProperty("R", var());
        Z.handleUiMessage(var(o));
        auto P = JSON::parse(JSON::toString(presets["Glide vocal"])); P["pure"].getDynamicObject()->setProperty("sample", "user1");
        Z.handleUiMessage(msg("params", "params", P));
        Thread::sleep(1500);   // analysis runs on a worker thread
        const double r2 = renderRms(*A, 57, 300);
        check(r2 > 0.005, "PURE plays the page's sample");
    }
    std::printf("== macro automation reaches the patch\n");
    {
        Z.handleUiMessage(msg("params", "params", presets["Sine bass"]));
        auto* m4 = dynamic_cast<AudioParameterFloat*>(A->getParameters()[3]);   // Sine bass: macro 4 = SUB
        renderRms(*A, 36, 5);
        const double a0 = renderRms(*A, 36, 200); *m4 = 1.f; const double a1 = renderRms(*A, 36, 200);
        check(std::abs(a1 - a0) > 0.003, "moving macro 4 changes the sound");
        *m4 = 0.f;
    }
    std::printf("== project save → reopen (no editor)\n");
    {
        auto P = JSON::parse(JSON::toString(presets["Glide vocal"])); P["pure"].getDynamicObject()->setProperty("sample", "user1");
        Z.handleUiMessage(msg("params", "params", P));
        Thread::sleep(200);
        std::vector<float> ref; const double ra = renderRms(*A, 57, 300, &ref);
        MemoryBlock state; A->getStateInformation(state);
        check(state.getSize() > 50000, "the project keeps the sample audio");
        std::unique_ptr<AudioProcessor> B(createPluginFilter());
        B->prepareToPlay(48000, 256); B->setStateInformation(state.getData(), int(state.getSize()));
        Thread::sleep(1500);
        std::vector<float> got; const double rb = renderRms(*B, 57, 300, &got);
        // (sample-exact equality isn't expected: the spectral reader's noise phases are random per note)
        const double dB = 20 * std::log10(rb / ra);
        std::printf("    saved %.4f  reopened %.4f rms (%.2f dB)\n", ra, rb, dB);
        check(rb > 0.005, "the reopened project sounds");
        check(std::abs(dB) < 0.5, "at the same level as the saved one");
    }
    std::printf("\n%s (%d failed)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
