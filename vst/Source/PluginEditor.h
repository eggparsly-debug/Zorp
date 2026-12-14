#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginProcessor.h"

// Milestone 1 editor: JUCE's generic parameter list (every control works and is automatable).
// The real Zorp UI comes later — either the prototype's ui.html in a WebView, or a native redraw.
class ZorpEditor : public juce::AudioProcessorEditor {
public:
    explicit ZorpEditor(ZorpProcessor& p);
    void paint(juce::Graphics&) override;
    void resized() override;
private:
    juce::GenericAudioProcessorEditor generic;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ZorpEditor)
};
