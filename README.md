# Echo 84

An echo effect for the Akai MPC Sample (as a Knob FX) and the other
standalone MPCs: tempo-synced repeats that can be darkened and thinned on
every pass, with a ping-pong mode.

| Knob | Parameter | Range |
|---|---|---|
| 1 | Time | Note values from 1/32 to 1/1, with triplets (T) and dotted values (D). Follows the MPC's tempo. |
| 2 | Feedback | 0..99. How much of each repeat comes back. 0 is a single echo; 99 rings for a very long time but always fades in the end. |
| 3 | Send | 0..100. How much of the input goes into the echo. The dry signal always passes unchanged. |
| SHIFT + 1 | Low Damp | Flat, or 80 Hz to 800 Hz: thins out the lows of each repeat. |
| SHIFT + 2 | High Damp | 630 Hz to 12.5 kHz, or Flat: darkens each repeat. |
| SHIFT + 3 | Mode | Single (repeats in the centre) or Pan (repeats bounce between left and right). |

The touchscreen also has an output **Level** (-24..+12 dB).

The first echo is always an exact, undamped copy of the input; the damping
works on the repeats after it, so they get darker and thinner the longer
they ring. The damping labels are the damping frequencies: the filters'
corners sit about an octave below them (Low Damp) or a little below them
(High Damp).

No latency. Silence in gives silence out once the repeats have died away.

## Install on an MPC Sample
Needs firmware 1.4.0 or later.
1. In **MIDI Config**, turn on **Dev Enhancements (Beta)** and **Custom
   Plug-In Support**.
2. Enter **SD Card Access** mode and copy the folder
   `uniqid - VST - Echo 84` into a folder named `VST2 Plugins` at the top
   of the microSD card.
3. Eject the card on the computer, then leave SD Card Access mode.
   **Echo 84** is at the bottom of the FX Select list.

## Build
With the [MPC Plugin Builder SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk)
(tested with SDK 1.1 and Zig 0.17.1), run from the SDK's folder:

```
python3 tools/build.py path/to/echo84
```

The MPC version is written to `build/uniqid - VST - Echo 84/` in this
folder. Add `--target desktop` for a macOS VST2 bundle
(`build/desktop/Echo 84.vst`) to try in a desktop host.

## How it works
1. Both input channels are mixed to mono and sent, at the Send level, into
   one delay line.
2. **Time:** the delay is the chosen note value at the host tempo, counted
   in whole milliseconds (rounded down). When Time or the tempo changes, the
   old and new delays are crossfaded over 20 ms instead of gliding, so the
   pitch doesn't bend.
3. **Feedback:** each repeat goes back into the line through a loop filter
   that is level-flat from 25 Hz up (a slight cut below 20 Hz keeps
   offsets from building up) and delays the deep bass a little more than
   the rest, which softens the attack of each repeat slightly.
4. **High Damp** is a one-pole low-pass in the loop; when it is on, the
   loop also gets a few hundredths of a millisecond shorter. **Low Damp**
   is a one-pole high-pass of the "DC blocker" kind, which also lifts the
   highs a hair. Both act only on the repeats.
5. **Mode:** in Single the echo is added to both sides. In Pan the left side
   gets the echo at the full delay and the right side an earlier tap a
   little past half the delay, both at twice the level, so the repeats
   alternate right, left, right...

## Disclaimer
This is an independent project. It is not affiliated with, endorsed by or
sponsored by Akai Professional or inMusic. All product names and
trademarks belong to their owners. "VST" is a trademark of Steinberg Media
Technologies GmbH.

## License
MIT; see [LICENSE](LICENSE). The compiled plugin includes the MPC Plugin
Builder SDK's framework, which is MIT-licensed by inMusic Brands, Inc.; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
