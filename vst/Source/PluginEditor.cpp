#include "PluginEditor.h"
#include "BinaryData.h"

using namespace juce;

WebBrowserComponent::Options ZorpEditor::makeOptions(ZorpEditor& self) {
    auto o = WebBrowserComponent::Options{}
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withInitialisationData("zorpHost", true)
        .withResourceProvider([&self](const String& url) { return self.serve(url); })
        .withEventListener("zorp", [&self](const var& m) {
            if (m["type"].toString() == "hello") { self.pageReady = true; self.sendState(); return; }
            if (m["type"].toString() == "savePatch") { self.savePatch(m["name"].toString(), m["text"].toString()); return; }
            if (m["type"].toString() == "size") { self.setChassis(double(m["w"]), double(m["h"])); return; }
            self.proc.handleUiMessage(m);
        });
#if JUCE_WINDOWS
    o = o.withBackend(WebBrowserComponent::Options::Backend::webview2)
         .withWinWebView2Options(WebBrowserComponent::Options::WinWebView2{}
             .withUserDataFolder(File::getSpecialLocation(File::userApplicationDataDirectory).getChildFile("Zorp").getChildFile("WebView2"))   // keeps saved presets, cards and CC maps
             .withBackgroundColour(Colour(0xff15171a))
             .withStatusBarDisabled());
#endif
    return o;
}

ZorpEditor::ZorpEditor(ZorpProcessor& p) : AudioProcessorEditor(&p), proc(p), web(makeOptions(*this)) {
    addAndMakeVisible(web);
    setResizable(true, true);
    setChassis(1400, 1077);   // the chassis' natural size (the page confirms it once it loads)
    seenState = proc.stateVersion.load();
    web.goToURL(WebBrowserComponent::getResourceProviderRoot());
    proc.editorOpen = true;
    startTimerHz(30);
}

ZorpEditor::~ZorpEditor() { stopTimer(); proc.editorOpen = false; }

std::optional<WebBrowserComponent::Resource> ZorpEditor::serve(const String& url) {
    const auto path = url.fromFirstOccurrenceOf(WebBrowserComponent::getResourceProviderRoot(), false, false).upToFirstOccurrenceOf("?", false, false);
    if (path.isEmpty() || path == "/" || path == "index.html" || path == "/index.html") {
        std::vector<std::byte> data(static_cast<size_t>(BinaryData::zorp_plugin_htmlSize));
        std::memcpy(data.data(), BinaryData::zorp_plugin_html, data.size());
        return WebBrowserComponent::Resource{std::move(data), "text/html; charset=utf-8"};
    }
    return std::nullopt;
}

void ZorpEditor::sendState() { web.emitEventIfBrowserIsVisible("state", proc.stateForUi()); }

void ZorpEditor::timerCallback() {
    if (!pageReady) return;
    if (const int v = proc.stateVersion.load(); v != seenState) { seenState = v; sendState(); }   // the host loaded a project / preset
    // MIDI from the DAW → the page (key lights, CC learn)
    std::array<std::array<uint8_t, 3>, 256> mb;
    if (const int n = proc.readMidiForUi(mb.data(), int(mb.size())); n > 0) {
        Array<var> list;
        for (int i = 0; i < n; i++) { Array<var> e; e.add(int(mb[size_t(i)][0])); e.add(int(mb[size_t(i)][1])); e.add(int(mb[size_t(i)][2])); list.add(var(e)); }
        web.emitEventIfBrowserIsVisible("midi", var(list));
    }
    // macros moved by host automation → the page's knobs
    if (const uint32_t md = proc.macroDirty.exchange(0)) for (int i = 0; i < 4; i++) if (md & (1u << i)) {
        auto* o = new DynamicObject(); o->setProperty("i", i); o->setProperty("v", proc.macroValue(i)); web.emitEventIfBrowserIsVisible("macro", var(o));
    }
    proc.collectGarbage();
    zc::Status S; bool got = false; for (int t = 0; t < 4 && !(got = proc.readStatus(S)); t++) {}
    if (!got) return;
    auto arr = [](const double* v, int n) { Array<var> a; for (int i = 0; i < n; i++) a.add(v[i]); return var(a); };
    auto obj = [] { return new DynamicObject(); };
    static const char* SRCN[] = {"osc1", "osc2", "pure"};
    static const char* SLOT[] = {"env2", "env3", "lfo1", "lfo2", "lfo3"};
    static const char* MOD[] = {"env1", "env2", "env3", "lfo1", "lfo2", "lfo3", "m1", "m2", "m3", "m4", "vel", "key", "mw", "pb"};
    auto* st = obj();
    st->setProperty("voices", S.voices); st->setProperty("load", S.load); st->setProperty("gr", S.gr);
    { auto* m = obj(); static const char* MN[] = {"osc1", "osc2", "pure", "sub", "noise", "out"}; for (int k = 0; k < 6; k++) m->setProperty(MN[k], S.meter[k]); st->setProperty("meter", var(m)); }
    { auto* l = obj(); static const char* LN[] = {"smooth", "alias", "trans", "level", "voices"}; for (int k = 0; k < 5; k++) l->setProperty(LN[k], S.led[k]); st->setProperty("led", var(l)); }
    { Array<var> c; for (int b = 0; b < 3; b++) c.add(arr(S.comp[b], 3)); st->setProperty("comp", var(c)); }
    { auto* b = obj(); b->setProperty("note", S.bass[0]); b->setProperty("db", S.bass[1]); b->setProperty("add", S.bass[2]); st->setProperty("bass", var(b)); }
    { auto* ph = obj(); auto* po = obj(); for (int s = 0; s < 3; s++) { ph->setProperty(SRCN[s], arr(S.phx[s], S.nphx[s])); po->setProperty(SRCN[s], arr(S.pos[s], S.npos[s])); } st->setProperty("phx", var(ph)); st->setProperty("pos", var(po)); }
    { Array<var> e; for (int i = 0; i < S.nAct; i++) e.add(arr(S.env[i], 3)); st->setProperty("env", var(e)); }
    { auto* lv = obj(); for (int k = 0; k < 14; k++) if (S.liveHas[k]) lv->setProperty(MOD[k], S.live[k]); st->setProperty("live", var(lv)); }
    { auto* lp = obj(); auto* me = obj(); for (int sl = 0; sl < 5; sl++) {
        if (S.lfoOn[sl]) lp->setProperty(SLOT[sl], arr(S.lfoPh[sl], S.nlfo[sl]));
        if (S.menvOn[sl]) { Array<var> v; for (int i = 0; i < S.nmenv[sl]; i++) v.add(arr(S.menv[sl][i], 3)); me->setProperty(SLOT[sl], var(v)); } }
      st->setProperty("lfoPh", var(lp)); st->setProperty("menv", var(me)); }
    { Array<var> sn; for (int i = 0; i < S.nAct; i++) sn.add(arr(S.snd[i], S.nsnd[i])); st->setProperty("snd", var(sn)); }
    web.emitEventIfBrowserIsVisible("status", var(st));
}

void ZorpEditor::savePatch(const String& name, const String& text) {
    const auto dir = File::getSpecialLocation(File::userDocumentsDirectory).getChildFile("Zorp patches");
    dir.createDirectory();
    chooser = std::make_unique<FileChooser>("Save Zorp patch", dir.getChildFile(File::createLegalFileName(name)), "*.zorp");
    chooser->launchAsync(FileBrowserComponent::saveMode | FileBrowserComponent::canSelectFiles | FileBrowserComponent::warnAboutOverwriting, [text](const FileChooser& fc) {
        auto f = fc.getResult(); if (f == File()) return;
        if (!f.hasFileExtension("zorp")) f = f.withFileExtension("zorp");
        f.replaceWithText(text);
    });
}

// the window is exactly the chassis: same aspect ratio at any size, so there's never dead space around it
void ZorpEditor::setChassis(double w, double h) {
    if (!(w > 100 && h > 100)) return;
    const double ar = w / h; if (std::abs(ar - aspect) < 1e-4 && getWidth() > 0) return;
    aspect = ar;
    getConstrainer()->setFixedAspectRatio(ar);
    setResizeLimits(int(560 * ar), 560, int(2400 * ar), 2400);
    int tw = getWidth();
    if (tw <= 0) {   // first open: as big as fits comfortably on the screen, at most natural size
        auto area = Desktop::getInstance().getDisplays().getPrimaryDisplay() ? Desktop::getInstance().getDisplays().getPrimaryDisplay()->userArea : Rectangle<int>(0, 0, 1600, 1000);
        const double sc = std::min({1.0, area.getWidth() * 0.9 / w, area.getHeight() * 0.85 / h});
        tw = int(std::round(w * sc));
    }
    setSize(tw, int(std::round(tw / ar)));
}

void ZorpEditor::paint(Graphics& g) { g.fillAll(Colour(0xff15171a)); }
void ZorpEditor::resized() { web.setBounds(getLocalBounds()); }
