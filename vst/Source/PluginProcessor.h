#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <array>
#include "dsp/ZorpDSP.h"

// The Zorp plugin. The editor is the prototype's own page (in a web view); it sends the same messages it sends the
// browser engine ('params', 'noteOn', 'mw' …) and gets 'status' back. The patch tree the page sends is the plugin's
// state, so a Cakewalk project reopens exactly as it was saved.
class ZorpProcessor : public juce::AudioProcessor {
public:
    ZorpProcessor();
    ~ZorpProcessor() override;
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Zorp"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 2.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Zorp"; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // ---- page ↔ plugin (message thread) ----
    void handleUiMessage(const juce::var& m);
    juce::var stateForUi();                       // reply to the page's 'hello'
    std::atomic<int> stateVersion{0};             // bumps when the host loads a state (the editor re-sends it to the page)

    // ---- audio → page ----
    struct Status { std::atomic<float> load{0}, peak{0}, gr{1}; std::atomic<int> voices{0}; std::atomic<double> sr{48000}; } status;
    int readMidiForUi(std::array<uint8_t, 3>* dst, int max);

private:
    void publishPatch(const std::string& json);   // parse → engine parameters (message thread) → swapped in by the audio thread
    void pushCmd(int type, int a, float v);

    zorp::Engine engine;
    std::vector<float> scratchR;

    // patch handover: message thread makes a Params, the audio thread takes it; old ones are freed off the audio thread
    std::atomic<zorp::Params*> incoming{nullptr};
    std::array<std::atomic<zorp::Params*>, 8> trash{};
    void sweepTrash();

    // page → audio commands (single producer: message thread)
    struct Cmd { int type, a; float v; };
    enum { cNoteOn = 1, cNoteOff, cMw, cPb, cPanic };
    juce::AbstractFifo cmdFifo{512}; std::array<Cmd, 512> cmdBuf{};
    // audio → page MIDI (single producer: audio thread)
    juce::AbstractFifo midiFifo{1024}; std::array<std::array<uint8_t, 3>, 1024> midiBuf{};

    std::atomic<int> mwCC{1};
    float mwVal = 0;   // audio thread

    // saved state (message thread)
    juce::CriticalSection stateLock;
    std::string patchJson, cardsJson = "{}", ccMapJson = "{}";

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ZorpProcessor)
};
