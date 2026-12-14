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
    setResizeLimits(760, 520, 3200, 2200);
    setSize(1280, 860);
    seenState = proc.stateVersion.load();
    web.goToURL(WebBrowserComponent::getResourceProviderRoot());
    startTimerHz(30);
}

ZorpEditor::~ZorpEditor() { stopTimer(); }

std::optional<WebBrowserComponent::Resource> ZorpEditor::serve(const String& url) {
    const auto path = url.fromFirstOccurrenceOf(WebBrowserComponent::getResourceProviderRoot(), false, false).upToFirstOccurrenceOf("?", false, false);
    if (path.isEmpty() || path == "/" || path == "index.html" || path == "/index.html") {
        std::vector<std::byte> data(size_t(BinaryData::zorp_plugin_htmlSize));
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
    auto* st = new DynamicObject();
    auto& S = proc.status;
    const float pk = S.peak.exchange(0.f);
    st->setProperty("voices", S.voices.load());
    st->setProperty("load", S.load.load());
    st->setProperty("gr", S.gr.load());
    auto* meter = new DynamicObject(); meter->setProperty("out", pk * 2); st->setProperty("meter", var(meter));
    auto* led = new DynamicObject(); led->setProperty("level", S.gr.load() < 0.98f ? 1 : 0); st->setProperty("led", var(led));
    web.emitEventIfBrowserIsVisible("status", var(st));
}

void ZorpEditor::paint(Graphics& g) { g.fillAll(Colour(0xff15171a)); }
void ZorpEditor::resized() { web.setBounds(getLocalBounds()); }
