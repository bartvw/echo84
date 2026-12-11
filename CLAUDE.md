# Echo 84: notes for Claude

## What this is
An echo effect for Akai's standalone MPCs, mainly the **MPC Sample**, where
it runs as a Knob FX. It is a VST 2.4-ABI plugin built with inMusic's
MIT-licensed [MPC Plugin Builder SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk).
Describe it only as "an echo effect" (README, comments, commit messages).

Signal chain: dry L/R unchanged; (L+R)/2 × Send → one delay line; tap at
D (note value at the host tempo, whole ms rounded down, less 2 samples at
48 kHz); feedback = Feedback gain × loop filter → High Damp one-pole
low-pass → Low Damp DC blocker → back into the line. Single: tap on both
sides. Pan: 2 × tap at D on the left, 2 × tap at floor(D_ms/2 × 48.188) − 2
(48 kHz samples, scaled) on the right. × Level.

## Files
- `src/Echo84.cpp`: all the DSP and the plugin definition.
- `plugin.json`: name, vendor, uid, version, Knob FX mapping (`knobs`,
  `shiftKnobs`, by parameter **index**).
- `ui.json`: screen layout for the touchscreen MPCs.
- `README.md`, `LICENSE` (MIT), `THIRD_PARTY_NOTICES.md` (the SDK's MIT
  notice; it must ship with every binary release).
- `build/`, `dist/`: build output and release zips, git-ignored.

## Build and test
Run from the SDK's folder. Always pass `--zig` with a pinned Zig: without it
the SDK's `build.py` runs an unpinned `pip install ziglang`.

```
python3 tools/build.py path/to/echo84 --zig /path/to/zig            # MPC (arm32+arm64) + native test build
python3 tools/build.py path/to/echo84 --target desktop --zig ...    # macOS VST2: build/desktop/Echo 84.vst
.sdk-tools/host_sim path/to/echo84/build/native/echo-84.dylib test --sr 44100   # also --sr 48000
```

- `build.py` must report `0 errors, 0 warnings` (knob labels: 8 characters
  at most). `host_sim test` must PASS with **0 warnings** at both 44.1 and
  48 kHz. The MPC runs at 44.1 kHz.
- Check sound changes by rendering test signals through the native build
  and listening. Say when a change hasn't been heard yet.

## Rules that must not break
- **Identity:** vendor `uniqid` and uid `HMzR` must match between
  `plugin.json` and the code, and never change: the MPC and saved projects
  identify the plugin by them.
- **Parameters:** order and ids are fixed and saved in projects:
  0 `level` (dB), 1 `time` (choice, 16 note values), 2 `feedback`
  (0..99), 3 `send` (0..100), 4 `lowdamp` (choice, Flat first), 5
  `highdamp` (choice, Flat last), 6 `mode` (Single, Pan). Choice lists must
  keep their order. The Knob FX mapping refers to these indices. Never
  reorder; only append.
- **Parameter 0 nudge:** the MPC host sets parameter 0 to 1.0 or 0.0 and
  straight back on every prepare. That's why it is Level, and why Level is
  held for 50 ms after `reset()`.
- **Resets** (a double press on Stop makes the MPC suspend and resume, so
  the framework calls `prepare()`/`reset()`): the delay line and filter
  states are cleared, the input fades in over 5 ms. Nothing may boost the
  first audio after a reset.
- **Stability:** at Feedback 99 the loop gain is 0.991 and the loop filter
  is normalised to 0 dB (mean over 200 Hz–18 kHz) with no peak above
  +0.01 dB anywhere up to Nyquist, at every sample rate. Any change to the
  loop filter must keep that (render a loud burst at Feedback 99 and check
  that the tail decays to silence at 44.1 and 48 kHz).
- **No latency.** The first echo is an exact copy of the input (integer
  tap, no interpolation).
- **Audio thread:** no allocation, locks, logging or file access in
  `process()`. The delay line is allocated in `prepare()` (a whole note at
  30 BPM). The host processes **in place** (inputs and outputs share
  memory): read a frame's inputs before writing its outputs. Handle any
  block size up to the announced maximum.
- **Design constants** (Feedback and Send tables, damping corner tables,
  loop filter poles/zeros/delay, High Damp advance, Pan tap factor) set the
  plugin's character. If you change one, say so and why.
- **Version:** bump both `plugin.json` `"version"` and `info.version`
  (1.0.0 = 1000) together.
- **Public repo hygiene:** no other manufacturers' product names,
  trademarks, code, firmware, audio or data in files, comments or commit
  messages.

## Releases
1. Bump the version (both places), build all targets, run `host_sim` at
   44.1 and 48 kHz.
2. Annotated tag `vX.Y.Z`: what changed, the SDK and Zig versions, and the
   SHA-256 of `VST/echo-84-arm64.so`.
3. Zips (no macOS `._*` metadata; use `ditto --norsrc --noextattr`):
   - `Echo84-X.Y.Z-MPC.zip`: the `uniqid - VST - Echo 84/` build folder
     plus README, LICENSE, THIRD_PARTY_NOTICES.md;
   - `Echo84-X.Y.Z-macOS-VST2.zip`: `Echo 84.vst` plus the same three
     files. It is ad-hoc signed, not notarized: release notes should
     mention `xattr -dr com.apple.quarantine`.
4. GitHub release from the tag, with both zips.

## Installing on an MPC Sample
Firmware 1.4.0+, with **Dev Enhancements (Beta)** and **Custom Plug-In
Support** on in MIDI Config. In SD Card Access mode, copy the build folder
into `VST2 Plugins` at the top of the card, remove macOS `._*` files from
it, eject, then leave SD Card Access mode and re-add the effect. Never use
the SDK's network tools (`mpc_remote.py`, `mpc_firmware.py`) for the MPC
Sample; it installs through the card only.

## Tempo
Time follows `ctx.transport.bpm` whenever the host reports a tempo
(`tempoValid`), playing or not; 120 BPM if it reports none. Clamped to
30–300 BPM. A change of Time or tempo crossfades the old and new taps over
20 ms (no pitch glide).
