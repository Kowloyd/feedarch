# FEEDARCH

Experimental feedback processor. Version 0.10.0 contains **Phases 1 to 8** and a trial plugin: the
framework-independent DSP core with eight stereo feedback lines and the 8 x 8 matrix. The
plugin in `plugin/` (AU, VST3, standalone) has a plain window; the final one comes in Phase 10.

## Build and test

Needs CMake 3.22+ and a C++20 compiler. There are no other dependencies.

    cmake -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build --config Release
    ctest --test-dir build -C Release --output-on-failure      # add -LE soak to skip the long tests

Sanitizers: `-DFEEDARCH_SANITIZE=address,undefined` or `-DFEEDARCH_SANITIZE=thread`.
The thread build is slow; `feedarch_tests --only thread` runs just the test that uses two threads.

## Plugin

    cmake -B build -DCMAKE_BUILD_TYPE=Release -DFEEDARCH_BUILD_PLUGIN=ON

downloads JUCE 8.0.10 and also builds the plugin and a host test. `.github/workflows/build.yml` does
this for Mac and Windows when started by hand. Installation: `docs/INSTALL.md`.

## Listen

    build/feedarch_scenes scenes.wav      # scenes and morph, recorded with the capture engine
    build/feedarch_random random.wav 1    # RANDOM ALL from a seed, then MUTATE
    build/feedarch_infinite infinite.wav    # INFINITE and memory
    build/feedarch_evolve evolve.wav    # LFOs, a timeline and autonomous evolution
    build/feedarch_render --pluck out.wav --tail 30 line1.delay=730 line1.feedback=100
    build/feedarch_render my.wav out.wav --tail 60 line1.feedback=115 line1.filter=6000 line2.enabled=1 line2.pitch=12

Run `feedarch_render` without arguments to list the parameters.

    build/feedarch_demo demo.wav        # one phrase, dry and then through the matrix

## Layout

| Path | Contents |
|---|---|
| `core/` | The DSP library. Links only the C++ standard library. |
| `plugin/` | The JUCE plugin and its host test. The only folder that knows JUCE. |
| `tests/` | Signal tests, plus 30- and 60-minute feedback sessions |
| `tools/` | Offline WAV renderer and the programs that made the demos |
| `docs/ARCHITECTURE.md` | Architecture, decisions, risks, roadmap and measured results of every phase |
| `demos/` | Listening demos, one per phase |

## What works

- Eight stereo lines. Line 1 is on by default; switch the others on with `lineN.enabled=1`.
- Every line has input level, delay (1 ms to 5 s), feedback (-120 to 120 %), pitch (+/-24 semitones),
  fine pitch, resonant filter, saturation, delay modulation, width, pan, dry/wet, output level,
  mute, solo, freeze and on/off.
- Filter types (`lineN.filter.type`): 0 low-pass, 1 high-pass, 2 band-pass, 3 notch, 4 comb, 5 twin.
- Distortion types (`lineN.saturation.type`): 0 soft, 1 hard, 2 asymmetric, 3 fold, 4 bits, 5 shred.
  `oversampling`: 0 off, 1 = 2x, 2 = 4x (default), 3 = 8x at 44.1 and 48 kHz; higher sample rates use less. Not used for bit reduction, nor in loops
  so short that the oversampling filter would change their pitch.
- Resonator (`lineN.resonator`, `.model`, `.tune`, `.decay`): 0 string, 1 bell, 2 metal, 3 glass.
- Time (`lineN.time`, `.speed`, `.segment`): stretches the loop, stands still or plays it backwards
  without changing pitch.
- Grains (`lineN.grain`, `.size`, `.density`, `.spray`, `.reverse`, `.scatter`): up to 16 at once.
- Spectral (`lineN.spectral`, `.smear`, `.shift`, `.warp`, `.freeze`): 43 ms frames.
- Space (`lineN.space.*`): lossless diffusion and stereo swirl in the loop; distance and movement at
  the output.
- Master section: filter, saturation, one-knob compressor, width, movement and reverb
  (`master.*`, `reverb*`). It works on the lines only; the dry signal stays untouched.
- Modulation: four LFOs (six shapes, free or in time with the host), two envelope followers and
  sixteen connections. `modN.target` takes the permanent ID of any sound parameter.
- Evolution (`evolution.*`): moves about 230 parameters around your settings and never beyond the
  range allowed for each. `ControlProgram::ranges` changes the selection and the ranges.
- Sound Sculptor (`sculptor.*`): growth, decay, oscillation or chaos over a chosen time.
- Timeline: up to 16 stages with curves, moving up to 64 parameters. Set it through
  `setControlProgram()`; see `tools/evolve.cpp` for an example.
- `regeneration`: makes up for what the loops lose, so a sound can go on without end.
- Everything random comes from `seed` and restarts with the host's transport. If the plugin is
  silent when playback starts, a bounce is identical to playback.
- INFINITE (`infinite`): shuts out new input and holds what is in the loops at the level it had.
  `infinite.release` sets how slowly it lets go, `infinite.input` how much new sound still enters,
  `infinite.freeze` freezes all lines, `infinite.propagation` replants fragments so that the sound
  keeps changing. While it is on, transposing lines go two passes up and two back.
- Memory (`memory.*`): remembers the last 60 s of input, lines or both. Plays loops at any speed and
  direction, stands still, or scatters fragments, into the lines or to the output.
- `saveSound()` and `restoreSound()` store what is in the loops and a held memory, for projects that
  should reopen with their sound. They must not run at the same time as `process()`.
- Randomize (`RandomizeEngine.h`): RANDOM ALL, ROUTING, CHARACTER and EVOLUTION with intensity 0 to
  100 %, locks for single parameters, lines and modules, repeatable seeds, and a history of 32.
  With `Audition` it listens to every candidate in the background and drops silent, shrill or
  repeated ones. Levels, mix, mute, solo, freeze, INFINITE, memory and the seed are never touched.
- Mutate (`MutateEngine.h`): changes a sound step by step. With `preserveCharacter` it never strays
  further from the original than the depth allows, however long it runs.
- Scenes (`SceneManager.h`): four complete sounds. `scene.select` glides to one in `scene.time`
  seconds; `scene.morph` blends it into `scene.morph.to`. After a change in `SceneManager`, send
  `bank()` to `AudioEngine::setScenes()`. Levels, mix, INFINITE, memory and the seed stay yours.
- Capture (`AudioEngine::capture()`): records the output or only the lines to WAV (16, 24 or 32-bit
  float), with pause and resume. A slow disk loses counted samples but never stops the sound.
- `ParameterStore::setAll()` applies a whole configuration at once.
- The matrix: `line2.from5=60` sends line 5 into line 2. All 64 connections work, -120 to 120 %;
  a line's connection to itself is its feedback control. Sends are taken before width, pan, output
  level and mute, so a muted line still feeds the others.
- Ready-made serial and parallel routings in `Routing.h`; any other values are free routing.
- Lines that feed each other in a circle share one energy control. A chain without a way back is
  not held back at all.
- At 100 % feedback the sound holds. Above that it grows, then settles at a controlled level.
- Freeze repeats the loop bit-exact, ignores new input, and can still be transposed and filtered.
- Output never exceeds -1 dBFS (sample peak). The limiter adds 2 ms of latency, reported by
  `latencySamples()`.

## Known limits

- The trial plugin has no editor for the timeline and no locks for Randomize.
- Types and switches cannot glide between scenes; they change halfway through.
- A scene glide does not replace what is already in the loops.
- "Lines only" recordings can exceed 0 dBFS. Use 32-bit float for them.
- Listening to a candidate takes one to two seconds and a second engine's memory (about 70 MB at
  48 kHz). It must run in the background.
- A seed gives the same result only from the same starting configuration, locks and version. The
  history therefore keeps the complete values.
- The governor decides once per pass. With delays of several seconds, an overload is therefore
  caught by the safety curve first and by the governor one pass later.
- Loops the governor has to hold back slowly lose content above about 12 kHz. Otherwise an almost
  inaudible whistle can take them over.
- INFINITE holds the energy stored in the loops. The audible level can still move by several dB,
  because lines add up differently as the sound changes.
- After release, the output follows the falling level by up to one loop length.
- `saveSound()` keeps the loops and a held memory, not the tails of reverb, resonators and diffusion.
- Movement is calculated about every 1.3 ms and smoothed over 20 to 50 ms, so LFOs above roughly
  10 Hz lose depth.
- Delay times are not part of the default evolution. They can be modulated, but change by crossfade.
- In standalone use without a transport, movement starts when it is switched on.
- With spectral processing on, a line cannot loop faster than about 43 ms.
- At 100 %, time and grains replace the pitch shifter. Grains follow the pitch controls themselves;
  time does not.
- Spectral shift moves in steps of 23 Hz. Time stretching suits tones better than drums.
- Low-pass filters in a dense network leave only bass in the end. A high-pass on some lines helps.
- Two lines that swap sound with opposite polarity cancel if they share one pan position. If a full
  network sounds empty, spread the lines with pan.
- Master saturation is not oversampled.
- Everything on in all eight lines takes about half of one core here; blocks of 64 samples can then
  miss their deadline. Use 128 or more for such settings.
- `loopGain()` is an upper bound. With mixed polarities a network can fade out even when it shows
  more than 100 %.
- The safety curve is not oversampled, so extreme overloads can alias.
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
