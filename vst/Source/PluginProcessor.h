#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <array>
#include "dsp/ZEngine.h"
#include <map>

// The Zorp plugin. The editor is the prototype's own page (in a web view); it sends the same messages it sends the
// browser engine ('params', 'noteOn', 'mw' …) and gets 'status' back. The C++ engine is a port of engine.js and reads
// the same patch tree, which is also the plugin's saved state.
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
    double getTailLengthSeconds() const override { return 3.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Zorp"; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // ---- page ↔ plugin (message thread) ----
    void handleUiMessage(const juce::var& m);
    juce::var stateForUi();
    std::atomic<int> stateVersion{0};
    std::atomic<bool> editorOpen{false};
    std::atomic<double> hostSr{48000};

    // ---- audio → page ----
    bool readStatus(zc::Status& s) const { return engine->readStatus(s); }
    int readMidiForUi(std::array<uint8_t, 3>* dst, int max);
    std::atomic<uint32_t> macroDirty{0};   // bit i: the host moved macro i (the editor tells the page)
    float macroValue(int i) const { return macros[size_t(i)]->get(); }
    void collectGarbage();

private:
    void publish();                 // parse the latest patch + cards → a Patch for the audio thread
    void pushCmd(int type, int a, float v);
    void applyHostMacros(zc::Patch& p);
    void applyCcMap(const juce::var& m);

    std::unique_ptr<zc::Engine> engine;
    std::vector<float> scratchR;
    std::array<juce::AudioParameterFloat*, 4> macros{};
    std::array<float, 4> lastMacro{{-1, -1, -1, -1}};

    std::atomic<zc::Patch*> incoming{nullptr};

    struct Cmd { int type, a; float v; };
    enum { cNoteOn = 1, cNoteOff, cMw, cPb, cPanic, cResetRun };
    juce::AbstractFifo cmdFifo{512}; std::array<Cmd, 512> cmdBuf{};
    juce::AbstractFifo midiFifo{1024}; std::array<std::array<uint8_t, 3>, 1024> midiBuf{};

    std::atomic<int> mwCC{1};
    // CC-mapped knobs keep working with the editor closed: path offset + knob range per CC
    struct CCMap { int64_t off = -1; zc::Spec spec; };
    juce::SpinLock ccLock; std::array<CCMap, 128> ccm{};

    // samples: the audio as the page sent it (saved in the project) and the analysed versions the engine plays
    struct Raw { std::string name; double sr = 48000; std::vector<float> L, R; };
    std::map<std::string, Raw> raws; zc::SampleLib lib; juce::CriticalSection libLock;
    juce::ThreadPool pool{1}; std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
    void addSample(const std::string& id, Raw raw);
    std::string samplesJson(bool pcm16);   // call with stateLock held
    juce::CriticalSection stateLock;
    std::string patchJson, cardsJson = "{}", ccMapJson = "{}";
    int loadHot = 0; double busy = 0; int busyBlocks = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ZorpProcessor)
};
