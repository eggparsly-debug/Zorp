#include "PluginProcessor.h"
#include "PluginEditor.h"

using namespace juce;

ZorpProcessor::ZorpProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", AudioChannelSet::stereo(), true)) {}

ZorpProcessor::~ZorpProcessor() {
    delete incoming.exchange(nullptr);
    for (auto& t : trash) delete t.exchange(nullptr);
}

bool ZorpProcessor::isBusesLayoutSupported(const BusesLayout& l) const {
    const auto out = l.getMainOutputChannelSet();
    return out == AudioChannelSet::stereo() || out == AudioChannelSet::mono();
}

void ZorpProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    engine.prepare(sampleRate, std::max(1, samplesPerBlock));
    scratchR.assign(size_t(std::max(1, samplesPerBlock)), 0.f);
    status.sr = sampleRate;
}

// ---------------------------------------------------------------- patch handover
void ZorpProcessor::sweepTrash() { for (auto& t : trash) delete t.exchange(nullptr); }

void ZorpProcessor::publishPatch(const std::string& json) {
    bool ok = false; const zorp::JVal P = zorp::JVal::parse(json, &ok);
    if (!ok || !P["osc1"].isObj()) return;
    auto* np = new zorp::Params(); zorp::paramsFromPatch(P, *np);
    sweepTrash();
    delete incoming.exchange(np);   // a patch the audio thread never took is simply replaced
}

void ZorpProcessor::pushCmd(int type, int a, float v) {
    int s1, n1, s2, n2; cmdFifo.prepareToWrite(1, s1, n1, s2, n2);
    if (n1 + n2 == 0) return;
    cmdBuf[size_t(n1 ? s1 : s2)] = {type, a, v}; cmdFifo.finishedWrite(1);
}

int ZorpProcessor::readMidiForUi(std::array<uint8_t, 3>* dst, int max) {
    int s1, n1, s2, n2; midiFifo.prepareToRead(max, s1, n1, s2, n2);
    for (int i = 0; i < n1; i++) dst[i] = midiBuf[size_t(s1 + i)];
    for (int i = 0; i < n2; i++) dst[n1 + i] = midiBuf[size_t(s2 + i)];
    midiFifo.finishedRead(n1 + n2); return n1 + n2;
}

// ---------------------------------------------------------------- audio
void ZorpProcessor::processBlock(AudioBuffer<float>& buffer, MidiBuffer& midi) {
    ScopedNoDenormals noDenormals;
    const auto t0 = Time::getHighResolutionTicks();
    if (auto* np = incoming.exchange(nullptr)) {
        engine.P = *np;   // Params is plain data: copying it never allocates
        for (auto& t : trash) { zorp::Params* e = nullptr; if (t.compare_exchange_strong(e, np)) { np = nullptr; break; } }
        if (np) incoming.store(np);   // trash full (editor closed for a long time): hand it back, it is retried next block
    }
    // commands from the page (its keyboard, wheel, panic)
    {
        int s1, n1, s2, n2; cmdFifo.prepareToRead(cmdFifo.getNumReady(), s1, n1, s2, n2);
        auto run = [this](const Cmd& c) {
            if (c.type == cNoteOn) engine.noteOn(c.a, c.v); else if (c.type == cNoteOff) engine.noteOff(c.a);
            else if (c.type == cMw) mwVal = c.v; else if (c.type == cPb) engine.pitchBend(c.v); else if (c.type == cPanic) engine.allOff();
        };
        for (int i = 0; i < n1; i++) run(cmdBuf[size_t(s1 + i)]);
        for (int i = 0; i < n2; i++) run(cmdBuf[size_t(s2 + i)]);
        cmdFifo.finishedRead(n1 + n2);
    }
    const int n = buffer.getNumSamples();
    if (int(scratchR.size()) < n) scratchR.resize(size_t(n));
    float* L = buffer.getWritePointer(0);
    float* R = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : scratchR.data();
    int pos = 0;
    auto renderTo = [&](int end) { while (pos < end) { const int len = std::min(128, end - pos); engine.render(L + pos, R + pos, len); pos += len; } };
    const int wheel = mwCC.load();
    for (const auto meta : midi) {
        const auto m = meta.getMessage(); renderTo(std::clamp(meta.samplePosition, 0, n));
        if (m.isNoteOn()) engine.noteOn(m.getNoteNumber(), m.getFloatVelocity());
        else if (m.isNoteOff()) engine.noteOff(m.getNoteNumber());
        else if (m.isPitchWheel()) engine.pitchBend((m.getPitchWheelValue() - 8192) / 8192.f);
        else if (m.isController() && m.getControllerNumber() == wheel) mwVal = m.getControllerValue() / 127.f;
        else if (m.isAllNotesOff() || m.isAllSoundOff()) engine.allOff();
        // the page sees notes and CCs too (key lights, CC learn, CC-mapped knobs)
        if (m.isNoteOnOrOff() || m.isController()) {
            int s1, n1, s2, n2; midiFifo.prepareToWrite(1, s1, n1, s2, n2);
            if (n1 + n2) { const uint8_t* r = m.getRawData(); midiBuf[size_t(n1 ? s1 : s2)] = {r[0], r[1], uint8_t(m.getRawDataSize() > 2 ? r[2] : 0)}; midiFifo.finishedWrite(1); }
        }
    }
    renderTo(n);
    for (int c = 2; c < buffer.getNumChannels(); c++) buffer.clear(c, 0, n);
    // status for the page
    float pk = 0; for (int i = 0; i < n; i++) pk = std::max(pk, std::max(std::abs(L[i]), std::abs(R[i])));
    status.peak = std::max(pk, status.peak.load());   // the editor takes it (and zeroes it) at ~30 Hz
    status.voices = engine.activeVoices(); status.gr = engine.limiterGain();
    const double took = Time::highResolutionTicksToSeconds(Time::getHighResolutionTicks() - t0), avail = n / std::max(1.0, getSampleRate());
    status.load = float(status.load * 0.9 + 0.1 * (took / std::max(1e-9, avail)));
}

// ---------------------------------------------------------------- page messages
void ZorpProcessor::handleUiMessage(const var& m) {
    const String type = m["type"].toString();
    if (type == "params") {
        const std::string js = JSON::toString(m["params"], true).toStdString();
        { const ScopedLock sl(stateLock); patchJson = js; }
        publishPatch(js);
    } else if (type == "cards") { const ScopedLock sl(stateLock); cardsJson = JSON::toString(m["cards"], true).toStdString(); }
    else if (type == "ccmap") { const ScopedLock sl(stateLock); ccMapJson = JSON::toString(m["map"], true).toStdString(); }
    else if (type == "mwcc") mwCC = jlimit(0, 127, int(m["cc"]));
    else if (type == "noteOn") pushCmd(cNoteOn, int(m["note"]), float(double(m["vel"])) / 127.f);
    else if (type == "noteOff") pushCmd(cNoteOff, int(m["note"]), 0);
    else if (type == "mw") pushCmd(cMw, 0, float(double(m["v"])));
    else if (type == "pb") pushCmd(cPb, 0, float(double(m["v"])));
    else if (type == "panic") pushCmd(cPanic, 0, 0);
    // 'sample', 'resetRun': arrive with the sampler / playhead port
}

var ZorpProcessor::stateForUi() {
    const ScopedLock sl(stateLock);
    auto* o = new DynamicObject();
    o->setProperty("sr", status.sr.load());
    o->setProperty("params", patchJson.empty() ? var() : JSON::parse(String(patchJson)));
    o->setProperty("cards", JSON::parse(String(cardsJson)));
    return var(o);
}

// ---------------------------------------------------------------- state (the patch tree, as JSON)
void ZorpProcessor::getStateInformation(MemoryBlock& destData) {
    const ScopedLock sl(stateLock);
    const std::string s = "{\"zorp\":18,\"params\":" + (patchJson.empty() ? std::string("null") : patchJson) + ",\"cards\":" + cardsJson +
                          ",\"mwcc\":" + std::to_string(mwCC.load()) + ",\"ccmap\":" + ccMapJson + "}";
    destData.replaceAll(s.data(), s.size());
}
void ZorpProcessor::setStateInformation(const void* data, int sizeInBytes) {
    bool ok = false; const zorp::JVal st = zorp::JVal::parse(std::string(static_cast<const char*>(data), size_t(sizeInBytes)), &ok);
    if (!ok || !st.isObj()) return;   // (milestone-1 XML states are ignored: the patch starts fresh)
    {
        const ScopedLock sl(stateLock);
        patchJson = st["params"].isObj() ? st["params"].dump() : std::string();
        cardsJson = st["cards"].isObj() ? st["cards"].dump() : "{}";
        ccMapJson = st["ccmap"].isObj() ? st["ccmap"].dump() : "{}";
    }
    if (st["mwcc"].isNum()) mwCC = std::clamp(st["mwcc"].i(1), 0, 127);
    if (!patchJson.empty()) publishPatch(patchJson);
    stateVersion++;
}

AudioProcessorEditor* ZorpProcessor::createEditor() { return new ZorpEditor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ZorpProcessor(); }
