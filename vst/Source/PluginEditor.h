#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include "PluginProcessor.h"

// The editor is the Zorp page itself, shown in a web view (WebView2 on Windows), wired to the C++ engine.
class ZorpEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit ZorpEditor(ZorpProcessor&);
    ~ZorpEditor() override;
    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void sendState();
    static juce::WebBrowserComponent::Options makeOptions(ZorpEditor& self);
    std::optional<juce::WebBrowserComponent::Resource> serve(const juce::String& url);

    ZorpProcessor& proc;
    juce::WebBrowserComponent web;
    bool pageReady = false;
    int seenState = 0;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ZorpEditor)
};
