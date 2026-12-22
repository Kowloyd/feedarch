# FEEDARCH

Experimental feedback processor. Version 0.2.0 contains **Phases 1 and 2**: the
framework-independent DSP core with eight independent stereo feedback lines. There is no matrix,
plugin or GUI yet.

## Build and test

Needs CMake 3.22+ and a C++20 compiler. There are no other dependencies.

    cmake -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build --config Release
    ctest --test-dir build -C Release --output-on-failure      # add -LE soak to skip the long tests

Sanitizers: `-DFEEDARCH_SANITIZE=address,undefined` or `-DFEEDARCH_SANITIZE=thread`.

## Listen

    build/feedarch_render --pluck out.wav --tail 30 line1.delay=730 line1.feedback=100
    build/feedarch_render my.wav out.wav --tail 60 line1.feedback=115 line1.filter=6000 line2.enabled=1 line2.pitch=12

Run `feedarch_render` without arguments to list the parameters.

    build/feedarch_demo demo.wav        # one phrase, dry and then through eight lines

## Layout

| Path | Contents |
|---|---|
| `core/` | The DSP library. Links only the C++ standard library. |
| `tests/` | Signal tests, plus 30- and 60-minute feedback sessions |
| `tools/render.cpp` | Offline WAV renderer |

## What works

- Eight stereo lines. Line 1 is on by default; switch the others on with `lineN.enabled=1`.
- Every line has input level, delay (1 ms to 5 s), feedback (0 to 120 %), pitch (+/-24 semitones),
  fine pitch, resonant filter, saturation, delay modulation, width, pan, dry/wet, output level,
  mute, solo, freeze and on/off.
- At 100 % feedback the sound holds. Above that it grows, then settles at a controlled level.
- Freeze repeats the loop bit-exact, ignores new input, and can still be transposed and filtered.
- Output never exceeds -1 dBFS (sample peak). The limiter adds 2 ms of latency, reported by
  `latencySamples()`.

## Known limits

- Lines feed back only into themselves. Cross-feedback is Phase 3.
- Saturation and the safety curve are not oversampled, so heavy drive can alias (Phase 4).
- The pitch shifter suits notes and chords. Drums and other sharp attacks can smear or double.
- With pitch shifting on, the loop removes content below 20 Hz, and shifting up also lowers the
  filter, so that repeated passes do not collect rumble or folded-back noise.
- Resonance is scaled to a peak gain of 1, so high settings make the rest of the sound quieter.
  Combined with a moving pitch, that can fade a loop out even at 120 % feedback.
- A constant pitch shift in a loop keeps climbing or falling until the sound leaves the audible range.
- The limiter controls sample peaks, not peaks between samples (true peak).
- Loops shorter than 20 ms use fractional delay for tuning. Held at 100 % or more, they slowly lose
  high frequencies and their tone keeps changing.
- Parameters are read once per `process()` call. Sample-accurate automation comes with the adapters.
- Tested on Linux x86-64 with GCC 13 and Clang 18 only. Windows, macOS and ARM are not yet verified.
