# Zorp

A guardrailed synth/sampler built to fill the gaps Vital leaves:
- mixable basic shapes with shape-card lines
- smooth sample scrolling (Pure: glide/tape)
- six type-aware filters with warp lanes
- cross synthesis between oscillators, Pure, Sub and Noise
- unison styles and Bass Lock
- per-step envelopes, seq/arp slots, playhead routes
- response curves on every route, plus MIDI CC learn

Guardrails sit under everything, so you can mess around freely.

## Status
- `prototype/zorp.html` — the finished browser prototype (proto 18.7). Open it in Chrome and play it with a MIDI keyboard.
- `prototype/src/engine.js` — all DSP. It runs both in an AudioWorklet and offline (node).
- `prototype/src/ui.html` — the UI. `prototype/tools/build.py` inlines both into one page.
- `prototype/tools/` — the engine test suites (`node tools/test_engine.js` etc.) and the UI smoke test.

## VST3 port: in progress (see `vst/README.md`)
Milestone 1 is done: the core voice path (shape oscillator, sub, analog filters, envelopes, play modes, guardrails) builds as a VST3. GitHub Actions builds a Windows `Zorp.vst3` on every push.

### Original plan
Plan, in order:
1. **Host shell.** Make a JUCE (or iPlug2) VST3 project: stereo out, MIDI in, Windows build for Cakewalk.
2. **Port the engine.** `engine.js` → C++ class by class (ZTable, ZGlide, filters, ZDist, FX, ZorpProcessor). The engine is plain DSP with no browser APIs, so this is a straight translation. Keep the node tests as reference renders and compare the C++ output against them.
3. **Parameters.**
   - Every knob with a `path` (see `MODSPEC` in the UI) becomes a host parameter. That gives Cakewalk automation lanes, and CC learn on top.
   - Macros are automation-only.
   - Tempo and transport come from the host, replacing the BPM box.
4. **UI.** Either embed `ui.html` in a WebView (fastest, since the UI talks to the engine only through `params` / `status` messages), or redraw it in JUCE later.
5. **Samples and patches.** Patch files stay `.zorp` JSON. Demo samples go in a resources folder.
