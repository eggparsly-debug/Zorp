#include "PluginEditor.h"

ZorpEditor::ZorpEditor(ZorpProcessor& p) : AudioProcessorEditor(&p), generic(p) {
    addAndMakeVisible(generic);
    setResizable(true, true);
    setSize(560, 720);
}

void ZorpEditor::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff0b0e10));
    g.setColour(juce::Colour(0xffb6ff4a));
    g.setFont(juce::FontOptions(18.f, juce::Font::bold));
    g.drawText("ZORP  ·  milestone 1", 12, 6, getWidth() - 24, 24, juce::Justification::centredLeft);
}

void ZorpEditor::resized() { generic.setBounds(getLocalBounds().withTrimmedTop(34)); }
