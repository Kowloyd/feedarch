# FEEDARCH technical architecture

December 22, 2026

FEEDARCH is an eight-line feedback processor for VST3, AU and standalone, built on a C++20 core that depends on no plugin framework. Phases 1 to 8, the sound engine with evolution, INFINITE, memory, Randomize, Mutate, scenes and recording, are built and tested. Presets and the plugin itself are still to come.

## Decisions

The four open points in the specification were settled on 22 December 2026.

| Question | Decision | Effect on the design |
| --- | --- | --- |
| Who is the plugin for? | Personal use only, no distribution, on both Mac and Windows | JUCE can be used free of charge under its [AGPLv3 option](https://forum.juce.com/t/do-i-need-the-starter-or-indie-licence/69021), and VST3 is [MIT since version 3.8](https://steinbergmedia.github.io/vst3_dev_portal/pages/VST+3+Licensing/VST3+License). Revisit this before giving the plugin to anyone else. |
| Does a DAW project reopen with the held sound? | Only if the user turns it on | Parameters are always saved. A “Save sound with project” switch, off by default, also saves the audio buffers (Phase 6). |
| May RANDOM ALL change output level and limiter? | No | Output level and limiter are excluded from randomization. Global mix is excluded too, as proposed (Phase 7). |
| Must an offline bounce match playback? | Yes | All randomness comes from a stored seed and restarts with the transport (Phase 5). |

## System structure and module dependencies

The core is a static library that links only the C++ standard library, so it builds and runs its tests with no plugin SDK installed.

![module dependencies](images/module-dependencies.png)

Lines never call each other. All cross-feedback goes through the matrix, so serial, parallel and free routing are three presets of one mechanism.

- Each processor has the same small interface: `prepare`, `reset`, `process`, and its latency in samples.
- Every parameter has a permanent numeric ID for automation and a permanent text key for JSON presets. Neither is ever reused.
- Scene Morph interpolates parameter values inside one engine. Buffers are never reset, so the sound continues through the change.

## DSP processing flow and feedback stability

A runaway loop is impossible by construction, because no sample enters a delay buffer without passing a curve that is bounded at +6 dBFS. Feedback above 100 % is therefore allowed.

![DSP processing flow](images/processing-flow.png)

The dry signal bypasses the loop and joins at the master section.

### How stability works

1. **Bounded curve.** It is an exact straight line up to 0 dBFS, so normal material is untouched. Above that it bends towards +6 dBFS.
2. **Energy governor.** Between 90 % and 100 % loop gain it fades in. From 100 % it holds the stored sound near −12 dBFS RMS instead of letting it pile up in distortion.
3. **DC blocker at 0.1 Hz.** A usual 5 Hz blocker, repeated on every pass, would erase low notes from a long hold. While pitch shifting is on it rises to 20 Hz, because a loop that steps downwards would otherwise collect inaudible rumble.
4. **Output limiter.** It guarantees −1 dBFS sample peak whatever happens upstream.

The governor measures the energy stored in the loop, not a running envelope. In a lossless network the total stored energy is constant, so lines that feed each other in a circle are governed together, by their combined energy. A chain without a way back cannot grow and is not governed.

### Exact feedback without per-sample routing

The engine processes chunks of 32 samples. The shortest delay, 1 ms, is at least 44 samples, so each chunk reads only audio from earlier chunks. The host buffer size cannot change the sound.

Modules that need latency, such as spectral processing, have it subtracted from their line’s delay. With a 2,048-point transform at 48 kHz, that line cannot loop faster than about 43 ms.

## Memory strategy

Every buffer is allocated in `prepare()`, on a non-audio thread, at the worst-case size for the current sample rate. The audio thread only reads and writes memory it already owns.

| Buffer | Format | Limit | Size at 48 kHz | Size at 192 kHz |
| --- | --- | --- | --- | --- |
| Delay lines, 8 × stereo | 64-bit | 5 s each, plus 2.1 s of history for time, modulation and pitch | 43.6 MB | 174.4 MB |
| Memory Engine, shared stereo pool | 32-bit | 60 s total | 23.0 MB | 92.2 MB |
| Capture ring, stereo | 32-bit | 4 s | 1.5 MB | 6.1 MB |

- Delay lines use 64-bit samples because a sound held for an hour passes through the loop tens of thousands of times, and rounding error accumulates on every pass.
- The Memory Engine records once and plays back, so 32-bit storage is enough. Its 60 s pool is divided among the lines that use it.
- A sample-rate change rebuilds every buffer and clears the sound. A host buffer-size change does neither, because working space depends only on the fixed 32-sample chunk.
- Presets store parameters only. Captured or frozen audio is stored only through the optional snapshot described under Decisions.

## Thread-safety strategy

The audio thread never waits: it takes no locks, allocates nothing, and touches no files or GUI objects. Each kind of data crosses threads by one fixed route.

| Data | From → to | Route |
| --- | --- | --- |
| Single parameter change | Host or GUI → audio | One atomic value per parameter, read at block start, then smoothed |
| Preset, scene or Randomize result | Message → audio | A complete snapshot in a lock-free mailbox, so the audio thread never sees half a preset |
| Meters and stability display | Audio → GUI | Atomic values; the GUI polls them |
| Recorded audio | Audio → writer thread | Single-producer, single-consumer ring; the writer thread creates the WAV file |
| Current evolved values | Audio → message | Snapshot mailbox in the other direction, for saving state |

- Randomize and Mutate compute their result on the message thread and deliver a finished snapshot.
- Evolution and modulation run on the audio thread, because their timing must follow the samples being rendered.
- If the disk falls behind and the capture ring fills, the recorder counts the lost samples and reports them. It never blocks the audio.

## Technical risks and solutions

The largest technical risk, eight lines feeding each other, is settled as far as stability goes: 300 random networks stayed bounded in Phase 3. Whether the results are musical still has to be judged by ear.

| Risk | Solution | Phase |
| --- | --- | --- |
| Matrix settings that explode or die at once | Governor on total stored energy; display the matrix’s loop gain; test random matrices | 3 |
| “All routing combinations” cannot be tested: 64 on/off connections give 2⁶⁴ states | Test each connection alone, every serial and parallel layout, then thousands of seeded random matrices | 3 |
| Pitch shifting in a loop climbs until it leaves the audible range | Damping in each line; optional shift that returns to its origin | 4 |
| Distortion in a loop creates alias tones that build up | 2× to 8× oversampling in the nonlinear modules only | 4 |
| Spectral and granular modules on eight lines overload the CPU | A CPU budget per module; spread transforms across chunks; run spectral only where enabled | 4 |
| Short loops held for a long time change tone, because fractional delay costs high frequencies | Accept as character; Freeze switches the loop to whole samples | 6 |
| Smart Random gives similar or silent results | Render each candidate offline for a short time, reject silence and near-duplicates | 7 |
| Capture loses audio on a slow disk | 4 s ring buffer, plus a visible count of lost samples | 8 |
| 60 presets that measure well but sound alike | Compare them by measurement, then judge by ear. Listening needs a musician and cannot be automated. | 9 |
| Hosts stop calling a silent plugin and cut off an INFINITE sound | Report an infinite tail to the host | 10 |
| A standard AU effect receives no MIDI, so CC mapping would fail in Logic Pro | Register the AU as a MIDI-controlled effect (`aumf`) | 10 |

## Development roadmap

Each phase ends with a buildable project and must pass its gate, plus every earlier gate, before the next one starts.

| Phase | Delivers | Gate |
| --- | --- | --- |
| 1 | Core, input/output, one stable line | Holds a chord for 60 minutes without drift |
| 2 | Eight stereo lines with §4 controls, Mute, Solo | Each line behaves alone exactly as in Phase 1 |
| 3 | 8 × 8 matrix, serial, parallel and free routing | Random matrices stay bounded and free of clicks |
| 4 | Pitch, resonance, filters, saturation, granular, time, space, spectral | Each module meets its measured target and CPU budget |
| 5 | Modulation, Evolution, Sound Sculptor, timeline | Same seed gives an identical render |
| 6 | Infinite Feedback, Memory Engine, Freeze | Holds and releases without clicks |
| 7 | Randomize, Mutate, locks, history, snapshot mailbox | Locked values never change; a seed reproduces its result |
| 8 | Scenes, Scene Morph, capture | Morph without clicks; recorded file matches the output |
| 9 | Presets, 60 factory presets, user bank | Save and reload gives identical sound; all 60 approved by ear |
| 10 | VST3, AU, standalone, GUI | Passes pluginval and Apple’s auval; restores state in Logic Pro |
| 11 | Optimization, long tests, release | All 20 tests from §21 on every platform |

The specification gives spectral processing and the space engine no phase, so both are placed in Phase 4. Its module list also lacks a SpectralProcessor, which Line 4 needs, so one is added. Master modules other than the limiter are also built in Phase 4.

## Phase 1 status and measured results

Phase 1 passes its gate: a chord held for 60 simulated minutes changed level by 0.05 dB at 100 % feedback and 0.03 dB at 115 %.

| Check | Result |
| --- | --- |
| Echo timing and level, 44.1 to 192 kHz | Within 0.02 % of theory |
| Decay at 80 % feedback | −19.382 dB/s, equal to theory |
| Buffer sizes 1 to 60,000 samples | Bit-identical output |
| Random parameters, 60 dB overloads, NaN and Inf | Peak never above −1 dBFS |
| 55 Hz tone after an hour at 100 % feedback | −0.11 dB |
| Memory allocation while processing | None |
| CPU, one line at 48 kHz, on the test machine | About 0.1 % of one core |
| Address, undefined-behaviour and thread sanitizers | No errors |

**Drift found and fixed.** The first governor used an ordinary 400 ms envelope. At 115 % feedback its ripple slowly reshaped the held sound, and the level moved 1.65 dB in an hour. Measuring the exact stored energy instead reduced that to 0.03 dB.

### Known limits

- Tested on Linux x86-64 with GCC 13 and Clang 18. Windows, macOS and ARM are not yet verified.
- The safety curve is not oversampled, so extreme overloads can alias until Phase 4.
- The limiter controls sample peaks, not true peaks between samples.
- In a 7.3 ms loop at 115 % feedback the overall level stays steady, but the balance of tones shifts by more than 20 dB within an hour.

## Phase 2 status and measured results

Phase 2 passes its gate: with the new controls at neutral, line 1 produces the same files as Phase 1, bit for bit, in four different settings.

Each line has every control listed in §4, plus on/off. The core now has 147 parameters.

| Check | Result |
| --- | --- |
| Eight lines together against the sum of eight rendered alone | Difference below −160 dBFS |
| Pitch shift, −24 to +24 semitones | Within 1 cent; at most 0.01 % of a pure tone’s energy strays |
| Resonant filter | −3.01 dB at cutoff; peak gain never above 0 dB |
| Freeze | Bit-identical after 500 repeats, with new input ignored |
| Every line control jumping across its range | No clicks |
| Eight lines, 100 to 120 % feedback, 60 simulated minutes | Level stays within 1.8 dB, no invalid samples |
| CPU, eight lines with pitch, modulation and saturation, 48 kHz | About 7.5 % of one core on the test machine |
| Address, undefined-behaviour and thread sanitizers | No errors |

**Problems found and fixed.** The first pitch shifter put notes off pitch when they did not fit its window, so its two read heads are now phase-aligned. A line that was switched on clicked, so its input now fades in.

### Known limits after Phase 2

- Lines feed back only into themselves until the matrix arrives in Phase 3.
- A constant pitch shift inside a loop climbs or falls until the sound leaves the audible range.
- High resonance combined with a moving pitch can fade a loop out even at 120 % feedback.
- The pitch shifter suits notes and chords; sharp attacks can smear or double.

## Phase 3 status and measured results

Phase 3 passes its gate: random matrices stay bounded, and rewiring the whole matrix during playback adds no clicks. With all cross-connections closed, the complete Phase 2 demo renders bit for bit the same.

The core now has 203 parameters. The 56 cross-connections run from −120 to 120 %, and each line’s Feedback control is its connection to itself.

| Check | Result |
| --- | --- |
| All 64 connections, one at a time | Correct delay, level and polarity; no leakage |
| Decay of an eight-line network at 90 % | −18.303 dB/s, equal to theory |
| 300 random networks | Bounded; those below 100 % loop gain fade out |
| 60 complete rewirings while a tone plays | As smooth as the pure tone |
| Lossless network at 100 %, 60 simulated minutes | Average level unchanged to 0.01 dB |
| Random network at ±120 %, 60 simulated minutes | Average level moved 0.8 dB, single seconds within 2.6 dB |
| CPU, eight lines, every control and all 64 connections, 48 kHz | About 6 % of one core on the test machine |

### How it behaves

- Dense matrices can reach loop gains of 800 % and more. The governor becomes steeper as the gain rises, so the level stays near that of a 120 % loop.
- The displayed loop gain is an upper bound. With mixed polarities, a network can fade out even when it shows more than 100 %.
- Sends are taken before width, pan, output level and mute, so a muted line still feeds the others.
- A ring of pitch shifts that adds up to zero keeps transforming the sound without drifting out of range.

## Phase 4, first half: status and measured results

Filter types, distortion types, oversampling and resonators are built and pass all short tests. With the new controls at neutral, the Phase 3 demo renders bit for bit the same. The 60-minute sessions were repeated with the second half.

| Module | What it adds to every line |
| --- | --- |
| FilterProcessor | Low-pass, high-pass, band-pass, notch, comb and twin-band filters |
| SaturationProcessor | Soft, hard, asymmetric, fold, bit reduction and shred; oversampling off, 2×, 4× or 8× |
| ResonanceProcessor | Twelve tuned resonances modelled on a string, bell, metal plate or glass |

- At 48 kHz, 8× oversampling lowers the strongest fold-back tone from −16.1 dB to −59.9 dB.
- By calculation, the resonator never amplifies inside a loop by more than 1.3 %, and that only for very low, very short glass sounds.
- With every control in use on eight lines, the core takes about 10 % of one core without oversampling, 20 % at 4× and 33 % at 8×. Eight resonators add about 5 %.
- At 88.2 and 96 kHz oversampling is limited to 4×, and at 176.4 and 192 kHz to 2×.

The second half added granular, spectral, time and space processing and the master section.

## Phase 4, second half: status and measured results

Phase 4 is complete, and the core has 424 parameters. With the new controls at neutral, the Phase 3 demo still renders bit for bit the same.

| Module | What it does |
| --- | --- |
| Time | Stretches the loop, stands still or plays backwards; pitch stays the same |
| Granular | Up to 16 grains per line, with size, density, spray, reverse and pitch scatter |
| Spectral | Smear, frequency shift, warp and freeze in 43 ms frames |
| Space | Diffusion and stereo swirl in the loop; distance and movement at the output |
| Master | Filter, saturation, compressor, width, movement and reverb |

| Check | Result |
| --- | --- |
| 60 random module settings at 88 % feedback | All fade out, so no setting adds energy |
| Loop with full spectral smear at 100 % | 0.2 dB change in one minute |
| Diffusion and swirl | Keep all energy |
| 2 s reverb | Falls 31.6 dB per second; theory says 30 |
| Earlier networks, 60 simulated minutes | Same results as in Phase 3 |
| Network with every module at 130 %, 60 simulated minutes | Keeps sounding; average level −20.3 to −23.5 dB |
| CPU, everything on in all eight lines, 48 kHz | 41 to 66 % of one core, depending on how busy the test machine was |

### What the tests uncovered

- Grains that fell into step could make a loop grow below 90 % feedback. The cloud is now limited to the average strength of its grains.
- Spectral smearing drained a 100 % loop within seconds. The measured loss is now restored.
- Spectral processing and diffusion clicked when switched on during playback. They now fill up or fade in first.

### Known limits after Phase 4

- With everything on in all eight lines, some 64-sample blocks miss their deadline. Use 128 samples or more for such settings.
- A line with spectral processing cannot loop faster than about 43 ms.
- Sound can settle in two lines of opposite polarity. At the same pan position they cancel, so a full network can seem silent. The default pan positions differ and avoid this.
- Low-pass filters in a dense network leave only bass in the end; a high-pass on some lines prevents it.

## Phase 5 status and measured results

Phase 5 passes its gate: the same seed gives a bit-identical render. A bounce also matches playback in a session that has been open for a while, provided the plugin is silent when playback starts.

| Module | What it does |
| --- | --- |
| Modulation | Four LFOs, two envelope followers and 16 connections to any sound parameter; LFOs run free or in time with the host |
| Evolution | Moves up to about 230 parameters on its own, each only within its allowed range |
| Sound Sculptor | Growth, decay, oscillation or chaos over 1 to 600 seconds |
| Timeline | Up to 16 stages with curves, moving up to 64 parameters |
| Regeneration | Lets the governor make up for losses, so a sound can go on without end |

The signal of control runs in one direction: your settings, then the timeline, then evolution and sculptor, then modulation, then the parameter limits. The core has 425 sound parameters and 87 that control movement.

| Check | Result |
| --- | --- |
| Same seed, any buffer size | Bit-identical |
| Evolution ranges, over 60 s | No parameter left its range; parameters that are not allowed never moved |
| Timeline values | Within 0.3 % of the requested curve |
| Square LFO on 13 different controls | No clicks |
| Loop at 40 % feedback with regeneration | Holds its level for a minute, as predicted |
| Everything evolving, 60 simulated minutes | Never silent, −17.0 to −8.2 dB RMS, no invalid samples |
| Cost of evolving 72 parameters with 16 modulations | About 1 % of one core |
| Memory and thread sanitizers on the new code | No errors |

**Regeneration was added in this phase.** The first test of autonomous evolution fell silent after about ten seconds, because moving filters and grains take more energy than the loops return. Phase 6 builds INFINITE on the same mechanism.

### Known limits after Phase 5

- Movement is smoothed over 20 to 50 ms, so LFOs above roughly 10 Hz lose depth.
- Delay times are not in the default evolution selection, because they change by crossfade and not by gliding.
- The other 60-minute sessions were last run in Phase 4. The Phase 3 demo still renders bit for bit the same.

## Phase 6 status and measured results

Phase 6 passes its gate: INFINITE holds and releases without clicks, and a held chord changed its average level by 0.1 dB in 60 simulated minutes.

| Function | What it does |
| --- | --- |
| INFINITE | Shuts out new input and holds the loops at the level they had; works even on lines with 0 % feedback |
| Release | Lets go over 0.05 to 60 seconds |
| Freeze all | Freezes every line at once |
| Self-propagation | Replants fragments of the sound, some transposed, so that it keeps changing |
| Memory | Remembers the last 60 seconds; plays loops at any speed or backwards, stands still, or scatters fragments |
| Memory regeneration | Slowly turns the kept fragment into what the lines play now |
| Save and restore sound | Stores the loops and a held memory for the “Save sound with project” option |

### Two faults found in earlier phases

**A held chord collapsed into a click.** After about eight minutes under INFINITE, a filtered loop still had the right energy, but all of it had gathered in one spike. The governor followed the energy sample by sample and always favoured the loudest spot by a hair. It now decides once per pass for the whole loop. The fault dates from Phase 1; earlier tests missed it because they ran with open filters.

**A 15.3 kHz whistle took over a dense network.** In a loop above 100 %, the tone that loses least wins in time. Loops that the governor has to hold back now lose a little above 12 kHz with every pass.

Because of these corrections, sounds at 90 % feedback and above differ slightly from Phase 5. Below that they are unchanged.

| Check | Result |
| --- | --- |
| Peak-to-average ratio of a held chord, 25 minutes | Grows by at most 8 % |
| INFINITE at 0 %, 50 % and 100 % feedback, five minutes | Level steady within 0.3 dB |
| Transposing lines under INFINITE, five minutes | 90 % of the energy stays between 60 Hz and 4 kHz |
| Memory feeding eight lines, 60 minutes | Settles between −10.5 and −13.6 dB; no runaway |
| Restored sound against the original | Match above 0.999 |
| Earlier long sessions, repeated for 30 to 60 minutes | Bounded and audible throughout; one 115 % loop varies by 0.14 dB |
| Everything on in all eight lines | 35 % of one core in the last run |

### Known limits after Phase 6

- INFINITE holds the energy in the loops. The audible level can still move by several dB, because lines add up differently as the sound changes.
- Saved sound does not include the tails of reverb, resonators and diffusion.
- With delays of several seconds, an overload is caught by the safety curve first and by the governor one pass later.

## Phase 7 status and measured results

Phase 7 passes its gate: in 2,000 random configurations no locked value changed, and the same seed always gave the same result.

| Function | What it does |
| --- | --- |
| RANDOM ALL | Chooses one of seven topologies and a role for every line, then values that suit them |
| RANDOM ROUTING, CHARACTER, EVOLUTION | Each changes only its own part |
| Intensity | 0 % changes nothing, 100 % leaves nothing of the old configuration |
| Smart Random | Listens to each candidate in the background, drops silent, shrill or repeated ones and matches loudness |
| Locks | Single parameters, whole lines, the matrix or whole modules |
| History | The last 32 configurations with complete values and seeds; the specification asked for 20 |
| MUTATE | Changes a sound step by step or continuously, with separate scopes and Preserve Character |

Output level, limiter, global mix, input level, mute, solo, freeze, INFINITE, memory and the seed are never randomized. Whole configurations now reach the audio thread at once, never half finished.

| Check | Result |
| --- | --- |
| 24 smart random configurations | None silent; 21 still sounding after 5 s; levels −22 to −14 dB |
| 60 random configurations, one minute each | No invalid samples, never above −1 dBFS |
| 500 mutations in a row with Preserve Character | Connections, types and switches unchanged; values stay near the original |
| Audible difference from the original (internal scale) | 1.06 after a mutation, 2.97 for another random sound |
| All long sessions, 30 simulated minutes each | Passed |

**Fault found and fixed.** Regeneration could build up inaudible swaying below 20 Hz in long loops, which used up headroom. Loops that the governor holds or lifts now lose what lies below 15 Hz, but only while there is something there to remove.

### Known limits after Phase 7

- Listening to one candidate takes one to two seconds and about 70 MB of extra memory, in the background.
- A seed repeats its result only from the same starting configuration, locks and version. The history therefore stores the complete values.

## Phase 8 status and measured results

Phase 8 passes its gate: scene changes add no clicks, and a recorded file matches the output.

| Function | What it does |
| --- | --- |
| Scenes A to D | Store four complete sounds; copy, swap, clear, name, and load one back onto the knobs |
| Scene select | Glides from what is sounding now to the chosen scene in 0.02 to 60 seconds, even in the middle of another glide |
| Scene Morph | Blends the selected scene into another one, by hand or by automation |
| Sound Capture | Records the output, or only the lines, as WAV: 16-bit, 24-bit or 32-bit float, with pause and resume |

A line that is on in only one scene fades in or out with its own settings. Output level, limiter, global mix, INFINITE, memory and the seed belong to the player and never change with a scene. A jump in the song goes straight to the selected scene.

Recording never blocks the sound. The audio thread writes to a four-second buffer and a separate thread writes the file. If the disk cannot keep up, lost samples are counted and reported.

| Check | Result |
| --- | --- |
| Seven scene changes on a held tone (roughness, pure tone about 1) | 1.12 with changes, 1.18 without |
| Changes of loop length during a glide | 2.1 at most, from crossfades between delay times |
| 20 simulated minutes of random scenes and morphs | No invalid samples, never above −1 dBFS, no silent stretch |
| 32-bit float recording against the output | Identical |
| 24-bit and 16-bit recording | Correct to the last bit of rounding |
| Same scene changes with different buffer sizes | Identical output |
| Phase 6 demo rendered with the Phase 7 and Phase 8 engines | Identical file |

**Fault found and fixed.** The first scene chosen after start-up jumped instead of gliding.

### Known limits after Phase 8

- Types and switches, such as the filter type, cannot glide. They change halfway, with a short crossfade inside the module.
- A glide does not replace what is already in the loops. Older sound fades at the pace of its feedback.
- If the program crashes during a recording, the file is complete only up to the last few seconds.
- Files above 4 GB continue in a second file, because WAV cannot hold more.
- Lines Only is recorded before the global mix, output level and limiter, so it can exceed 0 dBFS. Use 32-bit float for it.

## Trial plugin before Phase 9

A JUCE plugin with a plain window now wraps the engine: AU for Logic, VST3 for Ableton Live. It exists so that presets can be judged by ear on real material. The final window comes in Phase 10.

| Check, on Linux | Result |
| --- | --- |
| Plugin against the engine alone | Identical output |
| pluginval at its strictest level (10), window included | Passed |
| Project saved and reopened, with scenes | All values identical |
| Sound held by INFINITE after reopening | Within 0.2 dB |
| All parameters moving while audio runs, at three sample rates | No invalid output, no memory errors |

**Faults found and fixed.**

- After a change to a lower sample rate, diffusion and the comb filter wrote past the end of their memory. In a DAW this could have been a crash.
- After any change of sample rate, a line kept the pitch step of the old rate and was out of tune.
- A sound held by INFINITE faded after reopening, because its level was read before the loop had been measured.

The Mac and Windows versions have not been built yet.
