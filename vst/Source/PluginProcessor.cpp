#include "PluginProcessor.h"
#include "PluginEditor.h"

using namespace juce;

ZorpProcessor::ZorpProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", AudioChannelSet::stereo(), true)), engine(std::make_unique<zc::Engine>()) {
    // the four macros are host parameters (automation lanes in Cakewalk); everything else lives in the patch
    for (int i = 0; i < 4; i++) {
        auto* p = new AudioParameterFloat(ParameterID{"macro" + String(i + 1), 1}, "Macro " + String(i + 1), 0.f, 1.f, 0.f);
        addParameter(p); macros[size_t(i)] = p;
    }
}

ZorpProcessor::~ZorpProcessor() {
    delete incoming.exchange(nullptr);
    collectGarbage();
}

bool ZorpProcessor::isBusesLayoutSupported(const BusesLayout& l) const {
    const auto out = l.getMainOutputChannelSet();
    return out == AudioChannelSet::stereo() || out == AudioChannelSet::mono();
}

void ZorpProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    engine->prepare(sampleRate);
    scratchR.assign(size_t(std::max(1, samplesPerBlock)), 0.f);
    if (hostSr.exchange(sampleRate) != sampleRate) stateVersion++;   // the page re-reads the rate (sample decoding)
    if (!engine->patch() && !incoming.load()) publish();              // a fresh instance: the page's Init patch
}

void ZorpProcessor::collectGarbage() { while (auto* p = engine->takeRetired()) delete p; }

// ---------------------------------------------------------------- patch handover
void ZorpProcessor::publish() {
    std::string pj, cj;
    { const ScopedLock sl(stateLock); pj = patchJson; cj = cardsJson; }
    bool ok = true; zorp::JVal P = pj.empty() ? zorp::JVal() : zorp::JVal::parse(pj, &ok);
    if (!ok) return;
    if (!P.isObj()) P = zorp::JVal::parse("{}");   // defaults = the page's Init
    const zorp::JVal C = zorp::JVal::parse(cj);
    auto np = zc::buildPatch(P, &C);
    collectGarbage();
    delete incoming.exchange(np.release());   // a patch the audio thread never took is simply replaced
}

void ZorpProcessor::applyHostMacros(zc::Patch& p) { for (int i = 0; i < 4; i++) { const float v = macros[size_t(i)]->get(); p.P.macros[i].v = v; lastMacro[size_t(i)] = v; } }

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
    zc::Engine& E = *engine;
    if (E.canTakePatch()) if (auto* np = incoming.exchange(nullptr)) { applyHostMacros(*np); E.setPatch(np); }
    // host automation of the macros
    if (auto* pt = E.patchMut()) for (int i = 0; i < 4; i++) { const float v = macros[size_t(i)]->get(); if (v != lastMacro[size_t(i)]) { lastMacro[size_t(i)] = v; pt->P.macros[i].v = v; macroDirty.fetch_or(1u << i); } }
    {
        int s1, n1, s2, n2; cmdFifo.prepareToRead(cmdFifo.getNumReady(), s1, n1, s2, n2);
        auto run = [&E](const Cmd& c) {
            switch (c.type) {
                case cNoteOn: E.noteOn(c.a, int(c.v)); break; case cNoteOff: E.noteOff(c.a); break;
                case cMw: E.setMw(c.v); break; case cPb: E.setPb(c.v); break; case cPanic: E.panic(); break; case cResetRun: E.resetRun(); break;
            }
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
    auto renderTo = [&](int end) { while (pos < end) { const int len = std::min(128, end - pos); E.render(L + pos, R + pos, len); pos += len; } };
    const int wheel = mwCC.load(); const bool closed = !editorOpen.load();
    for (const auto meta : midi) {
        const auto m = meta.getMessage(); renderTo(std::clamp(meta.samplePosition, 0, n));
        if (m.isNoteOn()) E.noteOn(m.getNoteNumber(), std::max(1, int(m.getVelocity())));
        else if (m.isNoteOff()) E.noteOff(m.getNoteNumber());
        else if (m.isPitchWheel()) E.setPb((m.getPitchWheelValue() - 8192) / 8192.0);
        else if (m.isAllNotesOff() || m.isAllSoundOff()) E.panic();
        else if (m.isController()) {
            const int cc = m.getControllerNumber(), val = m.getControllerValue();
            if (cc == wheel) E.setMw(val / 127.0);
            else if (closed) {   // editor closed: CC-mapped knobs move here (with it open, the page does it and sends the patch)
                const SpinLock::ScopedTryLockType tl(ccLock);
                if (tl.isLocked() && ccm[size_t(cc)].off >= 0) if (auto* pt = E.patchMut()) {
                    const auto& c = ccm[size_t(cc)]; const double v = zc::zFromU(val / 127.0, c.spec);
                    if (std::isfinite(v)) *reinterpret_cast<double*>(reinterpret_cast<char*>(&pt->P) + c.off) = v;
                }
            }
        }
        if (m.isNoteOnOrOff() || m.isController()) {
            int s1, n1, s2, n2; midiFifo.prepareToWrite(1, s1, n1, s2, n2);
            if (n1 + n2) { const uint8_t* r = m.getRawData(); midiBuf[size_t(n1 ? s1 : s2)] = {r[0], r[1], uint8_t(m.getRawDataSize() > 2 ? r[2] : 0)}; midiFifo.finishedWrite(1); }
        }
    }
    renderTo(n);
    for (int c = 2; c < buffer.getNumChannels(); c++) buffer.clear(c, 0, n);
    // adaptive CPU guard (as the page's engine): a fast load estimate sheds the oldest voice when the block budget runs out
    const double dt = Time::highResolutionTicksToSeconds(Time::getHighResolutionTicks() - t0), bl = dt / std::max(1e-9, n / getSampleRate());
    if (std::isfinite(bl)) E.loadF += (std::min(3.0, bl) - E.loadF) * 0.02;
    if (E.loadF > 0.92 && ++loadHot > 40) { loadHot = 0; E.shed(); } else if (E.loadF < 0.8) loadHot = 0;
    busy += bl; if (++busyBlocks >= 200) { E.load = busy / busyBlocks; busy = 0; busyBlocks = 0; }
}

// ---------------------------------------------------------------- page messages
void ZorpProcessor::handleUiMessage(const var& m) {
    const String type = m["type"].toString();
    if (type == "params") {
        const var& P = m["params"];
        // the page's macro knobs → host parameters (so automation can be recorded)
        if (auto* arr = P["macros"].getArray()) for (int i = 0; i < 4 && i < arr->size(); i++) {
            const float v = jlimit(0.f, 1.f, float(double((*arr)[i]["v"])));
            if (std::abs(v - macros[size_t(i)]->get()) > 1e-6f) macros[size_t(i)]->setValueNotifyingHost(v);
        }
        { const ScopedLock sl(stateLock); patchJson = JSON::toString(P, true).toStdString(); }
        publish();
    } else if (type == "cards") { { const ScopedLock sl(stateLock); cardsJson = JSON::toString(m["cards"], true).toStdString(); } publish(); }
    else if (type == "ccmap") { { const ScopedLock sl(stateLock); ccMapJson = JSON::toString(m, true).toStdString(); } applyCcMap(m); }
    else if (type == "mwcc") mwCC = jlimit(0, 127, int(m["cc"]));
    else if (type == "noteOn") pushCmd(cNoteOn, int(m["note"]), float(double(m["vel"])));
    else if (type == "noteOff") pushCmd(cNoteOff, int(m["note"]), 0);
    else if (type == "mw") pushCmd(cMw, 0, float(double(m["v"])));
    else if (type == "pb") pushCmd(cPb, 0, float(double(m["v"])));
    else if (type == "panic") pushCmd(cPanic, 0, 0);
    else if (type == "resetRun") pushCmd(cResetRun, 0, 0);
    // 'sample': the sampler milestone
}

void ZorpProcessor::applyCcMap(const var& m) {   // {map: {cc: path}, specs: {cc: {min, max, curve, step}}}
    std::array<CCMap, 128> nm{}; const auto& R = zc::registry();
    if (auto* o = m["map"].getDynamicObject()) for (auto& kv : o->getProperties()) {
        const int cc = kv.name.toString().getIntValue(); if (cc < 0 || cc > 127) continue;
        const auto it = R.find(kv.value.toString().toStdString()); if (it == R.end()) continue;
        const var sp = m["specs"][kv.name]; if (!sp.isObject()) continue;
        zc::Spec s; s.min = double(sp["min"]); s.max = double(sp["max"]); s.step = sp.hasProperty("step") ? double(sp["step"]) : 0;
        const String cu = sp["curve"].toString(); s.curve = cu == "log" ? zc::C_LOG : cu == "sq" ? zc::C_SQ : zc::C_LIN;
        if (!(s.max > s.min)) continue;
        nm[size_t(cc)] = {int64_t(it->second), s};
    }
    const SpinLock::ScopedLockType sl(ccLock); ccm = nm;
}

var ZorpProcessor::stateForUi() {
    const ScopedLock sl(stateLock);
    auto* o = new DynamicObject();
    o->setProperty("sr", hostSr.load());
    o->setProperty("params", patchJson.empty() ? var() : JSON::parse(String(patchJson)));
    o->setProperty("cards", JSON::parse(String(cardsJson)));
    return var(o);
}

// ---------------------------------------------------------------- state: the patch tree as JSON
void ZorpProcessor::getStateInformation(MemoryBlock& destData) {
    const ScopedLock sl(stateLock);
    const std::string s = "{\"zorp\":18,\"params\":" + (patchJson.empty() ? std::string("null") : patchJson) + ",\"cards\":" + cardsJson +
                          ",\"mwcc\":" + std::to_string(mwCC.load()) + ",\"ccmap\":" + ccMapJson + "}";
    destData.replaceAll(s.data(), s.size());
}
void ZorpProcessor::setStateInformation(const void* data, int sizeInBytes) {
    bool ok = false; const zorp::JVal st = zorp::JVal::parse(std::string(static_cast<const char*>(data), size_t(sizeInBytes)), &ok);
    if (!ok || !st.isObj()) return;
    {
        const ScopedLock sl(stateLock);
        patchJson = st["params"].isObj() ? st["params"].dump() : std::string();
        cardsJson = st["cards"].isObj() ? st["cards"].dump() : "{}";
        ccMapJson = st["ccmap"].isObj() ? st["ccmap"].dump() : "{}";
    }
    if (st["mwcc"].isNum()) mwCC = std::clamp(st["mwcc"].i(1), 0, 127);
    applyCcMap(JSON::parse(String(ccMapJson)));
    if (const auto& P = st["params"]; P.isObj()) for (int i = 0; i < 4; i++) { const double v = P["macros"][size_t(i)]["v"].num(-1); if (v >= 0) macros[size_t(i)]->setValueNotifyingHost(float(v)); }
    publish();
    stateVersion++;
}

AudioProcessorEditor* ZorpProcessor::createEditor() { return new ZorpEditor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ZorpProcessor(); }
