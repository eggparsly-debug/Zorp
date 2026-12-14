# Zorp VST3 (JUCE)

The plugin is the whole browser prototype: the editor is the prototype's own page, and the sound comes from a C++ port
of its engine (`prototype/src/engine.js`) that renders the same audio — sample for sample on every preset.

## Get the plugin (no compiler needed)
1. Open the repo's **Actions** tab, then the latest **Build Zorp VST3** run.
2. Download the **Zorp-VST3-Windows** artifact and unzip it.
3. Copy the `Zorp.vst3` folder to `C:\Program Files\Common Files\VST3\`.
4. In Cakewalk, rescan plugins (Preferences → File → VST Settings → Scan).

There's also a **Zorp-Standalone-Windows** `.exe` for quick tests outside Cakewalk.
The editor needs Microsoft's WebView2 runtime, which Windows 10/11 already have.

## In Cakewalk
- **Everything in the page works**: presets, shape lines and custom cards, warps, unison, cross synthesis, PURE and
  sample mode, filters, FX, the mod matrix, macros, MUTATE/RANDOM, undo, patch files.
- **The patch is saved in the project**, including any audio files it plays (as 16-bit), so a project reopens as it
  was — even if you never open the plugin window.
- **Macros 1–4 are host parameters**: they get Cakewalk automation lanes; moving a macro knob in Zorp records
  automation, and automation moves the knob.
- **MIDI comes from Cakewalk.** The mod wheel CC you set in Zorp works with the window closed, and so do knobs you
  MIDI-learned in Zorp (CC map). Your keyboard's keys light up Zorp's on-screen keyboard.
- Your saved presets, cards, LFO shapes and CC map are shared by every Zorp instance (they live in
  `%APPDATA%\Zorp\WebView2`).
- The window resizes freely; the panel scales to fit.

## Build it yourself
```
nuget install Microsoft.Web.WebView2 -Version 1.0.1901.177 -OutputDirectory C:/wv2
cmake -S vst -B build -A x64 -DJUCE_WEBVIEW2_PACKAGE_LOCATION=C:/wv2
cmake --build build --config Release
```
JUCE 8 is downloaded automatically when CMake configures the project.
After changing the prototype, run `python prototype/tools/build.py` (writes `dist/zorp_plugin.html`) and copy it to
`prototype/zorp_plugin.html`; the plugin embeds that file.

## Layout
- `Source/dsp/` — the engine, a port of `engine.js` (no JUCE; the names match the JavaScript):
  - `ZCore.h` helpers, FFT, shape cards, spectral / cross warps, envelopes, shapers, noise, biquads
  - `ZParams.h` the patch tree as C++ structs, the JSON loader and the path registry the mod routes use
  - `ZOsc.h` table oscillator (shape lines, sample resynthesis, phase warps, FM / sync hooks)
  - `ZSample.h` sample analysis, the spectral Glide reader + morphs, tape reader, transient grains
  - `ZFilter.h` analog / harmonic / formant filters and their warps
  - `ZFx.h` cycle, drive, tone, cab, blend, delay, reverb / chorus, flanger / phaser, compressor, master EQ
  - `ZEngine.h` voices, mod sources (env / LFO / seq / arp slots, macros, wheel, velocity, key), unison, routing,
    cross synthesis, PURE, output guardrails, status for the page
- `Source/PluginProcessor.*` — page messages, host MIDI, macros, CC map, samples, project state.
- `Source/PluginEditor.*` — the page in a web view, status and MIDI back to it.
- `tests/engine_test.cpp` — run by CI before every build: renders every preset and 30 random patches and compares
  100 ms levels with recordings from the JavaScript engine (`reference_levels.json`).
- `tests/zrender.cpp` — renders a patch to raw audio, for comparing with the JavaScript engine.
- `tests/host_test.cpp` (`-DZORP_HOST_TEST=ON`) — the processor end to end: page messages, a sample sent by the page,
  macro automation, project save and reopen with no editor.

## How it was checked
Every preset and 90 random patches (unison, all warps, cross lanes, filter warps, every mod-source kind, FX) were
rendered by both engines: they match to float rounding (~1e-7). Sampler presets and 60 random sampler patches (every
morph, tape / glide, PURE cross lanes, sample-mode oscillators) also match to ~1e-7. The one kind of patch that
drifts apart is a self-oscillating, loop-warped filter, where last-bit `tanh` differences between the two maths
libraries grow chaotically; its level stays within ~2 dB.
