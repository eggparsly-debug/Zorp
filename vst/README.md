# Zorp VST3 (JUCE)

## Get the plugin (no compiler needed)
1. Open the repo's **Actions** tab, then the latest **Build Zorp VST3** run.
2. Download the **Zorp-VST3-Windows** artifact and unzip it.
3. Copy the `Zorp.vst3` folder to `C:\Program Files\Common Files\VST3\`.
4. In Cakewalk, rescan plugins (Preferences → File → VST Settings → Scan).

There's also a **Zorp-Standalone-Windows** `.exe` for quick tests outside Cakewalk.

## Build it yourself
```
cmake -S vst -B build -A x64     # uses your newest Visual Studio
cmake --build build --config Release
```
JUCE 8 is downloaded automatically when CMake configures the project.

## Layout
- `Source/dsp/ZorpDSP.h` — the DSP core, ported from `prototype/src/engine.js`. It has no JUCE dependency.
- `Source/PluginProcessor.*` — host parameters, MIDI handling and state.
- `Source/PluginEditor.*` — the UI (a generic parameter list for now).
- `tests/render_test.cpp` — offline checks, run by the CI before every build: tuning, distortion, level evenness, retrigger peaks, NaNs and ringing.

## Milestone 1 (done): the core voice path
- Shape-card oscillator: sine → tri → saw → square → pulse, with spectral morph. It's band-limited and level-matched.
- Sub oscillator, with round and -1/-2 octaves.
- Filters: SVF, Ladder, Diode, MS-20. They carry the proto-18.5 guardrails: no high-cutoff whistle, and full low end at low resonance.
- Amp envelope, plus Env 2 → cutoff.
- Poly, Mono and Legato modes, with glide, voice count and velocity.
- Same-note retrigger in place (no stacked repeats).
- 8 ms steal fade, and a 30 ms filter ring-down.
- Bass Lock (phase reset), DC blocker, and a look-ahead limiter with a 45 ms bass-safe hold.
- Every control is a host parameter, so it gets a Cakewalk automation lane and works with Cakewalk's MIDI learn.
- The defaults are the prototype's **Sine bass** preset.

## Next milestones
2. **Mod system:** LFOs, Env 3, macros, mod wheel with CC select, the route list with response curves and depth-via, and seq/arp slots.
3. **Oscillator 2:**
   - full card lines and custom cards
   - warp lanes (phase, shaper, spectral)
   - unison styles
   - the noise source
4. **Pure sampler:** STFT glide reader, tape mode, morphs, demo samples, sample loading.
5. **Cross synthesis:** spectral and time-domain modes, source-only.
6. **The other filters** (formant cascade, comb, harmonic types) and filter warps.
7. **FX chain:** drive, cab, tone, blend, delay, reverb, flanger. Also the compressor, master EQ/width, and the adaptive CPU guard.
8. **UI:** the prototype's `ui.html` in a WebView (it only exchanges `params` / `status` messages with the engine), then patch files and presets.

For every milestone: port, then compare offline renders against the JavaScript engine, then add checks to `tests/`.
