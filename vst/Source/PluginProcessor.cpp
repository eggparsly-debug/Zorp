#include "PluginProcessor.h"
#include "PluginEditor.h"

using namespace juce;
using APF = AudioParameterFloat;
using APC = AudioParameterChoice;
using APB = AudioParameterBool;
using API = AudioParameterInt;

// every parameter is a host parameter → Cakewalk automation lanes + its own MIDI learn.
// Defaults = the prototype's "Sine bass" preset.
AudioProcessorValueTreeState::ParameterLayout ZorpProcessor::createLayout() {
    std::vector<std::unique_ptr<RangedAudioParameter>> p;
    auto time = [](float lo, float hi) { NormalisableRange<float> r(lo, hi); r.setSkewForCentre(std::sqrt(lo * hi)); return r; };
    auto hz = [](float lo, float hi) { NormalisableRange<float> r(lo, hi); r.setSkewForCentre(std::sqrt(lo * hi)); return r; };
    // oscillator
    p.push_back(std::make_unique<APF>(ParameterID{"shape", 1}, "Osc shape (sin-tri-saw-sqr-pulse)", 0.f, 1.f, 0.f));
    p.push_back(std::make_unique<APF>(ParameterID{"oscLevel", 1}, "Osc level", 0.f, 1.f, 0.85f));
    p.push_back(std::make_unique<API>(ParameterID{"oscOct", 1}, "Osc octave", -3, 3, -1));
    p.push_back(std::make_unique<API>(ParameterID{"oscSemi", 1}, "Osc semitone", -12, 12, 0));
    p.push_back(std::make_unique<APF>(ParameterID{"oscFine", 1}, "Osc fine (cents)", -100.f, 100.f, 0.f));
    // sub
    p.push_back(std::make_unique<APF>(ParameterID{"subLevel", 1}, "Sub level", 0.f, 1.f, 0.f));
    p.push_back(std::make_unique<APC>(ParameterID{"subOct", 1}, "Sub octave", StringArray{"-1", "-2"}, 0));
    p.push_back(std::make_unique<APF>(ParameterID{"subRound", 1}, "Sub round", 0.f, 1.f, 0.f));
    // filter
    p.push_back(std::make_unique<APB>(ParameterID{"filtOn", 1}, "Filter on", true));
    p.push_back(std::make_unique<APC>(ParameterID{"filtType", 1}, "Filter type", StringArray{"SVF", "Ladder", "Diode", "MS-20"}, 1));
    p.push_back(std::make_unique<APF>(ParameterID{"cutoff", 1}, "Cutoff (Hz)", hz(20.f, 20000.f), 2400.f));
    p.push_back(std::make_unique<APF>(ParameterID{"res", 1}, "Resonance", 0.f, 1.f, 0.15f));
    p.push_back(std::make_unique<APF>(ParameterID{"keyTrack", 1}, "Key tracking", 0.f, 1.f, 1.f));
    p.push_back(std::make_unique<APF>(ParameterID{"drive", 1}, "Filter drive", 0.f, 1.f, 0.f));
    // amp envelope
    p.push_back(std::make_unique<APF>(ParameterID{"a", 1}, "Amp attack (s)", time(0.0025f, 8.f), 0.003f));
    p.push_back(std::make_unique<APF>(ParameterID{"d", 1}, "Amp decay (s)", time(0.005f, 8.f), 0.4f));
    p.push_back(std::make_unique<APF>(ParameterID{"s", 1}, "Amp sustain", 0.f, 1.f, 0.85f));
    p.push_back(std::make_unique<APF>(ParameterID{"r", 1}, "Amp release (s)", time(0.008f, 8.f), 0.12f));
    // env 2 → cutoff
    p.push_back(std::make_unique<APF>(ParameterID{"e2a", 1}, "Env2 attack (s)", time(0.0025f, 8.f), 0.002f));
    p.push_back(std::make_unique<APF>(ParameterID{"e2d", 1}, "Env2 decay (s)", time(0.005f, 8.f), 0.25f));
    p.push_back(std::make_unique<APF>(ParameterID{"e2s", 1}, "Env2 sustain", 0.f, 1.f, 0.f));
    p.push_back(std::make_unique<APF>(ParameterID{"e2r", 1}, "Env2 release (s)", time(0.008f, 8.f), 0.1f));
    p.push_back(std::make_unique<APF>(ParameterID{"e2amt", 1}, "Env2 → cutoff", -1.f, 1.f, 0.2f));
    // play style
    p.push_back(std::make_unique<APC>(ParameterID{"mode", 1}, "Play mode", StringArray{"Poly", "Mono", "Legato"}, 1));
    p.push_back(std::make_unique<API>(ParameterID{"voices", 1}, "Voices", 1, 8, 8));
    p.push_back(std::make_unique<APF>(ParameterID{"glide", 1}, "Glide (s)", 0.f, 1.f, 0.035f));
    p.push_back(std::make_unique<APF>(ParameterID{"velAmp", 1}, "Velocity → level", 0.f, 1.f, 0.25f));
    p.push_back(std::make_unique<API>(ParameterID{"pbRange", 1}, "Pitch bend range", 0, 24, 2));
    // guardrails + master
    p.push_back(std::make_unique<APB>(ParameterID{"bassLock", 1}, "Bass Lock", true));
    p.push_back(std::make_unique<APB>(ParameterID{"limiter", 1}, "Limiter", true));
    p.push_back(std::make_unique<APF>(ParameterID{"master", 1}, "Master", 0.f, 1.f, 0.8f));
    return {p.begin(), p.end()};
}

ZorpProcessor::ZorpProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "ZORP", createLayout()) {}

bool ZorpProcessor::isBusesLayoutSupported(const BusesLayout& l) const {
    const auto out = l.getMainOutputChannelSet();
    return out == AudioChannelSet::stereo() || out == AudioChannelSet::mono();
}

void ZorpProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    engine.prepare(sampleRate, std::max(1, samplesPerBlock));
    scratchR.assign(size_t(std::max(1, samplesPerBlock)), 0.f);
    pullParams();
}

void ZorpProcessor::pullParams() {
    auto f = [this](const char* id) { return apvts.getRawParameterValue(id)->load(); };
    auto& P = engine.P;
    P.shape = f("shape"); P.oscLevel = f("oscLevel"); P.oscOct = int(f("oscOct")); P.oscSemi = f("oscSemi"); P.oscFine = f("oscFine");
    P.subLevel = f("subLevel"); P.subOct = int(f("subOct")) + 1; P.subRound = f("subRound");
    P.filt.on = f("filtOn") > 0.5f; P.filt.type = zorp::FType(int(f("filtType"))); P.filt.cutoff = f("cutoff"); P.filt.res = f("res"); P.filt.key = f("keyTrack"); P.filt.drive = f("drive");
    P.amp.a = f("a"); P.amp.d = f("d"); P.amp.s = f("s"); P.amp.r = f("r");
    P.env2.a = f("e2a"); P.env2.d = f("e2d"); P.env2.s = f("e2s"); P.env2.r = f("e2r"); P.env2Amt = f("e2amt");
    P.mode = zorp::PlayMode(int(f("mode"))); P.voices = int(f("voices")); P.glide = f("glide"); P.velAmp = f("velAmp"); P.pbRange = f("pbRange");
    P.bassLock = f("bassLock") > 0.5f; P.limiter = f("limiter") > 0.5f; P.master = f("master");
}

void ZorpProcessor::processBlock(AudioBuffer<float>& buffer, MidiBuffer& midi) {
    ScopedNoDenormals noDenormals;
    pullParams();
    const int n = buffer.getNumSamples();
    if (int(scratchR.size()) < n) scratchR.resize(size_t(n));
    float* L = buffer.getWritePointer(0);
    float* R = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : scratchR.data();
    // split the block at each MIDI event so notes land on the right sample (in chunks of ≤ 128)
    int pos = 0;
    auto renderTo = [&](int end) {
        while (pos < end) { const int len = std::min(128, end - pos); engine.render(L + pos, R + pos, len); pos += len; }
    };
    for (const auto meta : midi) {
        const auto m = meta.getMessage(); renderTo(std::clamp(meta.samplePosition, 0, n));
        if (m.isNoteOn()) engine.noteOn(m.getNoteNumber(), m.getFloatVelocity());
        else if (m.isNoteOff()) engine.noteOff(m.getNoteNumber());
        else if (m.isPitchWheel()) engine.pitchBend((m.getPitchWheelValue() - 8192) / 8192.f);
        else if (m.isAllNotesOff() || m.isAllSoundOff()) engine.allOff();
    }
    renderTo(n);
    for (int c = 2; c < buffer.getNumChannels(); c++) buffer.clear(c, 0, n);
}

AudioProcessorEditor* ZorpProcessor::createEditor() { return new ZorpEditor(*this); }

void ZorpProcessor::getStateInformation(MemoryBlock& destData) {
    if (auto xml = apvts.copyState().createXml()) copyXmlToBinary(*xml, destData);
}
void ZorpProcessor::setStateInformation(const void* data, int sizeInBytes) {
    if (auto xml = getXmlFromBinary(data, sizeInBytes)) if (xml->hasTagName(apvts.state.getType())) apvts.replaceState(ValueTree::fromXml(*xml));
}

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ZorpProcessor(); }
