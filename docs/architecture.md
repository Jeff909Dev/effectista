# Architecture

The product, whose name lives in `shared/product.json` (§ Names), is an audio effect for VST3, Audio Unit and Standalone. SINGLE runs a chain of effects in series. STEP FX applies eight rhythmic effects to incoming audio on a tempo-synchronized grid. BUILD UPS combines a build macro, three levers, a quantized drop and a four-pad sampler. A live spectrogram shows how the processing changes the sound.

## Stack

- JUCE 8, pinned to upstream commit `501c07674e1ad693085a7e7c398f205c2677f5da`, in C++20. `npm run plugin:setup` clones it into `plugin/JUCE` from the official JUCE repository.
- The UI is Vite, React 19, strict TypeScript and Tailwind 4, embedded with `juce::WebBrowserComponent`. The editor serves `ui/dist` from the bundle's `Contents/Resources/webapp`. BinaryData would flatten the folders of a Vite build, so the build script copies the files into each bundle instead.
- PITCH uses Signalsmith Stretch and Signalsmith Linear (MIT), vendored in `plugin/third_party/`.

## Repository layout

```
shared/            the contract and every rule both sides run
  contract.ts      types, spec tables, parameter ids, messages and the laws of each effect
  build.ts         BUILD macro contributions before lever overrides
  step-fx.ts       STEP's normalize, paint, grid split, stepAt and dice
  presets.ts       resolvePreset over presets.json
  presets.json     the factory presets, read by both sides
  spectrum.ts      band edges and spectrumDb
  meter.ts         levelDb
  golden/          cases both test suites run
plugin/
  src/domain/      Params (the APVTS table), StepFx, Presets, Spectrum, Command, PluginState
  src/bridge/      Contract: every juce::var that crosses the WebView
  src/audio/       Engine, SingleChain, StepEngine, Capture, Dsp, Demo, and Analyser (the spectrogram)
  src/plugin/      PluginProcessor, PluginEditor, HoverRelay, MacSupport, and StepsHook and
                   DevicelessPlayer (the Standalone's DICEFX_STEPS hook for shots:real)
  tests/           DiceFxTests: unit tests, the golden runner, the audio tests and --process
  tests/reference/ Reference DSP for the parity tests
  scripts/         setup-juce, build-plugin, run-tests, build-id, make-icon, host-check
  tools/           the pitch-latency study, and DiceFxHostCheck (the host check's VST3 host)
  installer/       the .pkg builder, its checks and its scripts
  resources/icon/  the logo: mark.svg, icon.svg and its PNGs
ui/
  src/bridge/      juce.ts (the real bridge), mock/ (the in-browser engine), connect.ts
  src/components/  header, footer, meter, controls/, overlay/, single/, step-fx/, spectrogram/
  src/state/       use-engine, use-param, use-coalesced, use-step-fx-draft
  src/domain/      what the panels draw as data: the chain's knobs, the STEP rows, the grid's strokes
  scripts/         shots.mjs, audit.mjs, checks/; shots-real.mjs and its steps and lib (the real WebView)
```

## The contract

`shared/contract.ts` is the single source of truth for the seam between the UI and the engine, and for the rules both sides implement. The C++ side mirrors its types by hand in `plugin/src/domain/` and `plugin/src/bridge/Contract.{h,cpp}`. The TypeScript mock engine in `ui/src/bridge/mock/` mirrors the engine.

A rule that lives on both sides has a file of cases in `shared/golden/<rule>.json`. Each case is an input and the output the documented rule gives. `plugin/tests/GoldenTests.cpp` and `ui/src/golden.test.ts` run every case of every file. Each suite fails when a file has no runner or a runner has no file, so a change on one side fails until the other side matches. The goldens are:

| File | Rule | C++ | TypeScript |
|---|---|---|---|
| `build-macro.json` | five contributions and gate rate at ten positions | `buildMacro` | `buildMacro` |
| `params.json` | every host parameter in host order with its AU version | `paramSpecs` | `PARAMS` |
| `param-set.json` | what `param.set` keeps | `parseCommand`, `keepParam` | `keepParam`, the mock's `param.set` |
| `presets.json` | a preset resolved to the whole SINGLE chain | `findPreset` | `resolvePreset`, the mock's `preset.load` |
| `step-fx-normalize.json` | what the engine keeps of a grid | `stepFxOf` | `normalizeStepFx` |
| `step-fx-dice.json` | the STEP dice | `diceStepFx` | `diceStepFx` |
| `step-at.json` | the step under the transport, before ppq 0 too | `stepAt` (and STEP's engine) | `stepAt` |
| `mulberry32.json` | the dice's generator | `Mulberry32` | `mulberry32` |
| `spectrum-bands.json` | the 65 band edges | `spectrum::bandEdges` | `spectrumEdges` |
| `spectrum-db.json` | a band's power in dB | `spectrum::db` | `spectrumDb` |
| `level-db.json` | a meter's dBFS | `levelDb` | `levelDb` |

The C++ and TypeScript suites read the same fixtures for grid normalization, seeded patterns, random numbers and meter levels.

## State

`PluginState` (`plugin/src/domain/PluginState.h`) holds everything the plugin keeps:

- The host parameters, in an `AudioProcessorValueTreeState` built from `paramSpecs()`.
- The step grid comprises `steps`, `rate` and each row's steps. It is saved with the set and cannot be automated. When `step.setGrid` (including CLEAR) or `step.dice` changes the grid, `PluginState::apply` sends one `nonParameterStateChanged` notice on the message thread. Restoring a set sends none. JUCE forwards this notice to VST3 hosts only (see `implementation-notes.md`).
- The name of the last preset loaded.
- The internal clock's tempo and its play state.

The bridge's commands land in `PluginState::apply`, and `PluginState::view` draws the `EngineState` the UI receives. `PluginState::serial` rises with every change the UI should see, including host automation. The editor sends `dfx_state` when the serial moves.

The audio thread reads only atomics. These are the APVTS's raw values, grouped by meaning in `ParamAtomics`, the grid in `SharedGrid`, and the transport in `TransportState`. `SharedGrid` keeps one atomic per field. A grid that changes between two loads can give one chunk a mix of old and new fields.

The plugin state is the APVTS tree as XML, with four extra properties: `grid` (a `StepGrid` as JSON), `preset`, `internalBpm` and `version`. `setStateInformation` restores it on the message thread. A parameter the saved tree has no child for takes its default: a 1.0.x state has no `delay.*`, and the APVTS alone would keep what the instance had (`StateTests.cpp`).

## Host parameters

Every knob, toggle and modifier is a host parameter, together with the mode, MIX, OUTPUT, BYPASS, and each step row's on, amount and option. There are 77 parameters. The first 53 keep version hint 1, in this order.

- `mode`, `mix`, `output` and `bypass`. `bypass` is the host's bypass (`getBypassParameter`).
- `<kind>.on`, `<kind>.amount`, `<kind>.a` and `<kind>.b` for each SINGLE kind of the first release, in chain order: `pitch`, `drive`, `crush`, `filter`, `punch`, `pan`, `verb`.
- `step.<kind>.on` for each STEP row, `step.<kind>.amount` for the rows with an amount, and `step.<kind>.option` for the rows with an option.
- The same four for DELAY, listed in `SINGLE_KINDS_AFTER_STEP`.

The next 19 have version hint 2. They are the ten `build.*` controls followed by nine `sampler.*` controls. Version hint 3 appends `build.auto`, `build.roll.bank`, `build.roll.pad`, `build.hit.bank` and `build.hit.pad`, in that order. The host still sees two positions for MODE. The bridge sends the position as `baseMode`, and `mode` reports `build` while `build.on` is set. This keeps the normalized value of saved STEP automation at 1.

`PARAMS` is the host's parameter order. Never reorder it or rename an id. Only append. That is why DELAY's parameters come after STEP's while DELAY sits before VERB in the chain: a set saved with 1.0 finds each of its 49 parameters at the same index. Values cross the bridge in the units of their spec: semitones, cents, dB or 0..1, a bool as 0 or 1 and a choice as its index. The APVTS keeps a float through 0..1, so `PluginState` rounds what it reads to 1e-5 (0.72 reads 0.72, not 0.7200000286).

The UI sends `param.set` for a value and `param.gesture` around a knob drag, a key run or a wheel gesture (`ui/src/state/use-param.ts`). A `param.set` without an open gesture is a gesture of its own, so a host that records automation records one move.

## The bridge

| Direction | Name | Payload |
|---|---|---|
| JS to C++ | native function `dfx_command` | `Command`, answered with `CommandResult` |
| C++ to JS | `dfx_state` | `EngineState`, when it changes, at most 30 times a second |
| C++ to JS | `dfx_transport` | `TransportTick`, 30 times a second |
| C++ to JS | `dfx_spectrum` | `SpectrumFrame`, 30 times a second |
| C++ to JS | `dfx_hover` | where the mouse is while the plugin window is not key |

The commands are `ui.ready`, `param.set`, `param.gesture`, `step.setGrid`, `step.dice`, `preset.load`, `transport.setPlaying` and `transport.setBpm`. `contract.ts` documents each one. Every command resolves; none rejects.

`dfx_hover` exists because WebKit gives a page no mouse move without a button while its window is not key, and in Live the plugin window often is not key. `WebHoverWatch` (`MacSupport.mm`) puts a tracking area on the web view, `HoverRelay` sends the point at most every 30 ms, and the tooltip layer takes it.

## The modes

One mode processes at a time, and a change crossfades over 10 ms. `contract.ts` holds the exact law of each effect.

- SINGLE runs `pitch`, `drive`, `crush`, `filter`, `punch`, `pan`, `delay` and `verb`, in that order. Each has one main knob and two modifiers. A fresh instance loads INIT, with every stage at its neutral setting.
- STEP uses the host transport to locate the active step: `floor(ppq / stepBeats) mod steps`. Repeat, reverse and tape read a 20 s capture of incoming audio. The tape spin-up starts at the input and ends half a run behind it. See `shared/contract.ts` for the read-head equations.
- BUILD UPS runs the build chain, adds the sampler and returns the result to MIX. Its complete laws are in `shared/contract.ts`. `build.on` turns it on over the SINGLE or STEP selection, so `mode` keeps its two choices and saved MODE automation stays where it was.

## The audio engine

`Engine` (`plugin/src/audio/Engine.h`) plays the three modes, MIX, OUTPUT and BYPASS. `DiceFxProcessor::processBlock` only resolves the transport, plays DEMO when there is no input, and feeds the spectrogram.

### Two timelines

On the live timeline, each input sample enters the stereo capture (`Capture.h`, 20 s) and feeds PITCH's shifter when it runs. The timeline ring keeps the sample's ppq, tempo and play state. All three use the sample count since `prepareToPlay`.

The engine reads the parameter and grid atomics at each chunk's first input sample, including partial chunks at host block boundaries. A second ring stores each changed snapshot until the exact input sample where the next one starts. `prepare` reserves `latency() + 2` slots, enough for a change every sample and the previous snapshot at wrap. The first read covers the initial silence too, including values the host set between preparation and playback.

At sample `t`, the delayed timeline reads the audio, transport and controls from `t - latency()`. This includes MODE, MIX, OUTPUT, BYPASS, every SINGLE stage, every STEP row and all 24 BUILD UPS controls. The grid travels with the row settings so a new pattern from `step.dice` plays with its own settings. The UI shows edits immediately. Manual changes reach the sound after the same delay as automation.

Chunks end at multiples of 32 input samples, host block boundaries or the next delayed change, whichever comes first. A change can therefore land between two 32-sample boundaries even at 44.1 kHz, where the latency leaves a remainder of 12. `RealtimeTests.cpp` compares blocks of 1 and 4096 to -144 dBFS through a tempo change, a loop jump, the mode switch and BYPASS.

### Latency

PITCH is Signalsmith Stretch with `presetDefault` at the sample rate, with a fixed seed. The plugin reports `inputLatency() + outputLatency()` of that shifter from the constructor and from `prepareToPlay`, and never changes it. That is 5760 samples at 48 kHz (120 ms) and 5292 at 44.1 kHz. A latency that moved with PITCH would make Live re-align the track mid-song.

Signalsmith centres transposition at its analysis time. A separate reader follows semitones and FINE at `t - inputLatency()` and splits the shifter's calls at changes. Its output arrives `outputLatency()` samples later, alongside the delayed dry. PITCH's on/off and MIX use the full delay, as does the decision to blend back to dry at zero shift.

A study measured smaller configurations against the offline pitch reference, on a synthesized chord and a drum loop at five shifts. Every smaller block (`presetCheaper`, or 5120 down to 512 samples) lost 8 to 24 dB of partial purity on the chord. The bass partials smear, and at +7 st the bass lands up to 33 cents sharp. A 2048-sample block (43 ms) is cleaner on drums but loses 19 dB on chords. `plugin/tools/pitch-study/` holds the study's program, its decision rule and the run the latency was chosen from (`results.txt`). `run.sh` reruns it.

Signalsmith lands a sine within a few cents of a fractional shift: 440 Hz at +50 ct reads +55 ct, and 1 kHz reads +52 ct.

### SINGLE

`SingleChain` runs each stage on the delayed timeline. Each knob has a 20 ms smoother and the on/off switches crossfade over the same period. The modifiers sit inside each stage:

| Kind | a | b |
|---|---|---|
| PITCH | FINE: cents added to the shift | MIX against the delayed dry |
| DRIVE | TONE: a first-order tilt on the saturated signal, unity at 1 kHz, the highs times g and the lows over g (g = +6 dB at +1) | MIX |
| CRUSH | RATE: the sample-and-hold half against the bit half | MIX |
| FILTER | RESO: the SVF's k = 1.414 / 16^RESO | MOTION: +-2 octaves along a one-bar sine |
| PUNCH | SPEED: the four envelope times times 4^(1 - 2 SPEED) | SUSTAIN: the tail's gain, as the amount shapes the attack |
| PAN | WIDTH: the side times WIDTH | AUTO: a one-bar sine added to the position |
| DELAY | TIME: the tap, a note of `DELAY_TIMES` at the tempo, in whole samples | FEEDBACK: 0.9 FEEDBACK of the tap back in, through a 4 kHz one-pole |
| VERB | SIZE: `roomSize` | DAMP: `damping` |

MOTION and AUTO read one sine, `sin(2 pi (ppq mod 4) / 4)` at each delayed sample's ppq, through a 5 ms smoother so a loop jump does not click. The filter comes in from where the signal is: a low-pass starts holding the input and a high-pass starts at rest, so moving FILTER off 0 does not click either.

DELAY is a send. Each sample goes into a stereo line at DELAY times on, and the line's tap comes back on top, scaled by on. Its echoes ring on after the knob drops, and at 0 with an empty line it does nothing at all. The line holds 4 s and is allocated in `prepare`. TIME reads the tempo of the chunk's first sample on the delayed timeline, so it follows the host's tempo and the internal clock alike. When the tap moves (TIME turned, the tempo changed), the read crossfades linearly from the old tap to the new over 20 ms, and a move during a fade waits for it to end. What goes back in passes STEP ECHO's 4 kHz one-pole, so the first echo is the signal itself and each repeat is darker. Off, once its smoother falls under -80 dB (184 ms), the line empties. The exponential smoother would take 2 s to land on 0, and an echo turned back on before that replayed old echoes. A chain that starts empties the line and fades on in from 0, so the first echo, a TIME later, fades in too.

`SingleTests.cpp` compares the chain to the reference DSP in `plugin/tests/reference/` using the same delayed input. CRUSH, FILTER, PUNCH, PAN, DELAY and VERB match to the bit, and DRIVE to -144 dBFS. A fresh instance on INIT returns the input bit-for-bit after the reported latency. DELAY's own tests put an impulse's echo at its note's length (1/8T at 120 BPM is 8000 samples; 1/2 at 20 BPM holds at the line's 4 s), measure each repeat at 0.9 FEEDBACK of the one before (-6.94 dB at FEEDBACK 0.5) and 8.7 dB darker from 8 to 16 kHz against its lows, and check that no TIME change, tempo change or first echo clicks.

### STEP

`StepEngine` runs the `StepFx` on the delayed timeline. Where the output reads is a law that changes at each run, each repeat slice, each start, stop or jump:

- As it arrives: the delayed sample itself.
- REPEAT: slice k starts where the transport crosses k SLICEs after the run's first sample, and plays the run's first samples again. A slice is never a sample's remainder: at 124 BPM a 16th is 5806.45 samples, and a slice counted in whole samples left a one-sample slice that clicked.
- REVERSE: `s0 - 1 - i`.
- TAPE STOP: `s0 + i - i^2 / 2n`, holding at n/2 if the run outlasts n.
- TAPE START: `s0 + i^2 / 2n`, then on at full speed. This law keeps the curve, starts on the input with no jump and ends n/2 behind it.

Here `s0` is where the run started on this timeline, `i` the samples since, and `n` the samples from `s0` to the run's end at that moment's tempo. A run the transport enters part-way starts where it lands. STEP predicts the next delayed ppq from the current sample's tempo. A difference of more than one sample starts a new read at the landing, even inside the same run. Every read is clamped to the sample that plays, and a read the capture no longer holds is silence. Each change of law crossfades over 3 ms, with the old law carrying on under the new one.

FILTER, CRUSH, GATE, ECHO and VERB use a 3 ms envelope that fades in over the 3 ms before a run and out over its last 3 ms. Each envelope never moves faster than that ramp, so a start, a stop or a jump fades too. The echo and its own reverb keep ringing after a run and when the transport stops. At a fixed TIME and 120 BPM, where a step is a whole number of samples, the five kinds match the `StepFx` reference to the bit (`StepEngineTests.cpp`).

ECHO and SINGLE DELAY share `dsp::DelayTap` in `Dsp.h`. A TIME or tempo change crossfades both channels between the old and new reads over 20 ms. The return and feedback use the same blend. A change during the fade waits until it ends, then the latest request wins.

### BUILD UPS

All 24 controls travel in the same snapshots as the delayed input. `Engine::analyseBuild` reads them at Signalsmith's analysis centre, even when the shifter sleeps. `BuildMotion` saves one frame per sample alongside its transport. Catch-up and the delayed reader reuse it. Only the delayed reader plays the voices and reports the run and the manual latch. Chunks split at the pitch threshold and at the end of a fade. The ramp treats positions within 1e-9 beat of an integer as that beat, keeping the shifter asleep on the exact 75% sample for every block size.

A rising START BUILD captures LENGTH and arms the next strictly later four-beat bar. When stopped it starts at the current ppq and waits there for movement. `build.autoPressed` tracks the button. `build.auto` carries `running` (including the wait), `startPpq` and `bars`. The UI and mock can use `autoAmount` in `shared/build.ts` with the transport tick. The engine takes the maximum of this linear progress and the manual amount smoothed over 20 ms. A second press cancels the run and any scheduled drop, bringing the automatic contribution to zero over 50 ms.

The roll voice joins the shifted input before the high-pass filter. It rests below .02. Starting at .02, .5, .75 and .875 it retriggers 1, 2, 4 and 8 times per beat on delayed ppq grid lines. Playback follows macro pitch on top of BPM sync. Gain is −18 + 18b dB plus VOLUME. Only ROLL UP engages the four-cycle gate. Noise, the dedicated reverb and SPIRAL follow. The four manual voices, SAMPLE ROLL and COLOR stay on the separate sampler bus. SPACE shares the reverb send and ECHO has a separate line. Each voice fades its old read over 2 ms on retrigger.

The automatic landing is at `startPpq + 4 * bars`. DROP NOW brings it forward to the next bar, or lands immediately when stopped. Either landing fires the independent hit on that sample with BPM sync and VOLUME. It bypasses COLOR and leaves the manual repeat target alone. Build effects and returns fade to dry in 10 ms. Only a manual landing at a fader setting of at least .05 sets `dropped`, until the fader falls below .05. An automatic landing always releases the run without latching.

`Banks` reads version 1 of `~/Library/Application Support/<name>/banks.json` at construction. The name comes from the same product setting as the bundles. Up to 62 user banks precede the two synthesized banks. A worker decodes three independent selections, the four browsed pads, one roll pad and one hit pad. Each slot decodes its own files in bounded windows up to 120 seconds per pad. The factory sounds share immutable synthesis from prepare. Each slot publishes an atomic pointer. The single audio reader pins it until the delayed selection changes and revalidates the pointer before dereferencing. A message-thread timer reclaims retired audio once unpinned.

The bridge sends metadata only. `build.rollSound` and `build.hitSound` each report the requested bank and pad indices, the resolved name and whether the slot is loaded. Playback clamps the bank to the last available entry. Missing or pending audio is silent. The mock uses the two factory banks by default. `?mode=build&banks=demo` selects the eleven design banks by label. `?build=auto&bar=6` starts the mock playing at the beginning of bar six of eight, with the roll visible in the spectrum. Test processors use an injected catalog and generated audio under `.tmp/`.

### Mode, MIX, OUTPUT and BYPASS

A mode runs while it is heard. BUILD UPS fades over the current SINGLE or STEP selection. A mode that stops running starts again from silence. BYPASS crossfades to the delayed input over 10 ms, and once it is fully in, all modes stop, which cuts their tails. MIX and OUTPUT go through 20 ms smoothers. A mono bus plays the stereo engine and hears the mean of its two sides.

### Real time

`processBlock` never allocates, locks or logs. `RealtimeTests.cpp` replaces every `operator new` of the test binary and counts inside `processBlock`: zero, in blocks of 1, 512 and 4096 (more than prepared), through a mode switch, BYPASS, a tempo change, a jump and a stop. A 512-sample block at 48 kHz costs 21 us at rest, 87 us with every SINGLE kind on (DELAY included) and 20 us with every STEP row playing. That is under 1 % of the block's 10.7 ms. These move by a quarter from run to run with what else the Mac does. The worst block is about 250 us, when the shifter computes a spectrum. The shifter's `processSpectrum` is the largest cost, then JUCE's reverb.

The shifter plays only while PITCH is heard (`SingleChain::hearsPitch`: it shifts, it is on and its MIX is over 0, or its 20 ms fade still sounds). At 0 st 0 ct, off, at MIX 0, in STEP or fully bypassed it rests, and the chain reads the dry in its place. That took the cost at rest from 65 to 20 us, and STEP's from 72 to 20. The latency never moves. When PITCH comes back, `Engine::catchUpShifter` replays the capture's last 11520 samples at 48 kHz. It primes the shifter at the first audible pitch, then follows changes from the delayed reader up to Signalsmith's analysis time. This costs about 1 ms in one block (estimated from the shifter's 45 us per 512 samples). `SingleTests.cpp` checks that the dry stays intact up to the delayed change, that PITCH comes in without a gap and that a change of note and MIX matches a continuously running Signalsmith reference.

### DEMO

With no input bus (the Standalone), `Demo` writes the input. It plays two bars of house drums and bass, synthesized sample by sample from the transport's position: a kick on every beat, a clap on 2 and 4, a closed hat on the offbeats and a bass on the offbeat 16ths. It plays in time at any tempo and is silent when the clock stops.

### Printing a file

`DiceFxTests --process` plays a WAV through the real processor as a host would:

```sh
npm run plugin:test -- --process in.wav out.wav --bpm 124 --mode step --dice 42 --group drums --density 0.7 --tail 1
```

The options are `--preset`, `--mode`, `--set <param id>=<value>`, `--grid <StepGrid JSON>`, `--dice`, `--group`, `--density`, `--bpm`, `--block`, `--tail` and `--played <out.json>` (`plugin/tests/Cli.h`). The output has the latency taken out, is the input's length plus the tail, and is 32-bit float. `--played` writes what played: the tempo, the rate, the block, the latency taken out, both lengths and the `EngineState` after the commands, so a check knows the grid the dice dealt.

## Transport and latency

Inside a host, the host's ppq and tempo drive the grid and the LFOs. Live as an AU never says it plays, so a ppq that advances by one block counts as playing, including before beat zero. After a regular advance, one jump keeps playing through the loop boundary. The next block must advance again. An unchanged ppq stops the grid. A host that has said it plays is believed when it says it stopped. Without a playhead, the internal clock runs at `internalBpm` from the UI's play button. Stopped, the internal clock sits at ppq 0.

The Standalone has no input bus, so it never asks for the microphone. Its input is a demo loop synthesized in code.

The plugin always reports PITCH's latency and delays every path to match (§ The audio engine). A latency that moved with a parameter would make the host re-align the track mid-song, and STEP's grid must stay where the host's delay compensation puts it.

The page shows what plays now, not what arrives. The host's delay compensation lines the delayed output up with the song, and the Standalone plays it as it comes, so what you hear is the delayed timeline. `Engine::heard()` is that timeline's transport at a block's first sample, and the 30 Hz `dfx_transport` tick carries its ppq and play state (the tempo is the clock's now). At 124 BPM the latency is a whole 16th, and a tick from the input's transport lit the step after the one that sounded. In the Standalone, Play lights up when DEMO starts to sound, 120 ms after the click. `TransportTests.cpp` checks the tick through a loop jump and a stop, with a host and with the internal clock.

## The spectrogram

While the editor is open, `Analyser` (`plugin/src/audio/Analyser.h`) measures the input before the mode and the output after OUTPUT. The input it hears is the delayed one, so it lines up with the output. The audio thread writes a ring of the mid, (L + R) / 2, a ring of the side, (L - R) / 2, and a waveform column, without locks or allocation. The editor's 30 Hz timer runs a Hann-windowed FFT of the latest 4096 samples of each ring (at 44.1 and 48 kHz) and sums each of the 64 log-spaced bands from 30 Hz to 20 kHz. A full-scale sine inside one band reads 0 dB. `AnalyserTests.cpp` checks that at 44.1, 48 and 96 kHz, and that a sine on the left with its inverse on the right reads 0 dB in the side and the floor in the mid.

The side is there because the mid barely moves under PAN and WIDTH: WIDTH leaves it as it is, and a pan only dips it. `StereoTests.cpp` measures the side in the real engine's frames, over the bands from 200 Hz to 10 kHz. On stereo noise, WIDTH 0 leaves it at the floor (-90 dB), WIDTH 1 puts it 0.07 dB over the mid and WIDTH 2 6.09 dB over. On a mono input it is at the floor centred and equal to the mid hard left, and AUTO swings it from -53.8 to 0.0 dB over the mid within a bar.

Two things the picture needs from the engine, written into `contract.ts` § The spectrogram:

- The input is analysed from the dry path already delayed by the plugin's latency, so a transient sits in the same column on both sides. Otherwise the comparison draws a false difference on every hit.
- Each frame carries `ppq`, the transport position its output window's centre played at. The engine pushes each output sample with its delayed-timeline ppq (`Engine::process`'s output tap), and `Analyser::take` reads the one at the window's centre, N/2 samples before the newest. STEP places each column with it, so a step's effect lands above its cell, also across a loop jump. Only a frame before anything played has none; the page places it by the tick's clock less half the window. `TransportTests.cpp` checks the frame's ppq through a loop jump and a stop.

## The UI

The UI is a view: it sends commands and draws `EngineState`. It uses a shared design system: the tokens in `globals.css`, Geist, the controls, the overlays, the tooltip layer and the step grid. At rest the logo is amber, as is START BUILD in BUILD UPS. The playing LED, the playhead and the playing step take amber only while the transport plays.

### Layout

The shell is the header (the logo, the name, the build id, the three modes, the preset menu, the transport and BYPASS), the main area, and the footer (MIX, OUTPUT and the IN and OUT meters). The editor opens at 976 by 448, with a minimum of 912 by 424. Each SINGLE unit needs about 104 px for its two modifiers and their labels, so the eight units set the minimum width. At the default size the frequency plot is 136 px tall in SINGLE, 116 px in STEP and 88 px in BUILD UPS. Every control stays visible at both sizes.

The main area (`Main` in `app.tsx`) is a grid with the spectrogram in the first row in all three modes, the frequency axis on the left and the picture and its in/out strip beside it. The axis and the picture keep their place in the React tree across modes, so a mode switch keeps the picture and only stretches it to its new width.

`Main` also keeps PATTERN FOR and DENSITY in React state for the life of the page, including while SINGLE replaces the STEP panel. Only New pattern sends them to the engine, as arguments to `step.dice`. A fresh page starts at DRUMS and 50 %.

- **SINGLE** (`components/single/single-chain.tsx`). The second row is the chain, left to right in the order the sound goes through it: PITCH, DRIVE, CRUSH, FILTER, PUNCH, PAN, DELAY, VERB, a thin line linking each unit to the next. Each unit is its name on its on/off (an LED toggle, white when on), its main knob (56 px, the value inside, FILTER's `LP2k5` and PAN as `L40`), and its two modifiers (40 px, value inside, label under, DELAY's TIME as its note, `3/16`). Every range, default, step and label comes from `SINGLE_FX_SPECS` through `domain/single-fx.ts`. A knob's arc grows from the middle exactly when its default is the middle of its range, where it does nothing (PITCH, FINE, TONE, RATE, FILTER, PUNCH, SPEED, SUSTAIN, PAN and WIDTH). TIME's dotted 8th also sits mid-range, but a note is not an amount, so its arc grows from the left. Double-click returns a knob to its default. An effect that is off loses its raised panel and its knobs go grey, all still turning.
- **STEP FX** (`components/step-fx/step-fx-panel.tsx`). Three columns: the rows' names (84 px), the steps, and the settings (240 px). The axis sits over the names, and the picture spans exactly the steps' column, so a step and its sound share their x. Beside the picture are the pattern's controls: STEPS, RATE and the pattern's length, PATTERN FOR (the role groups, because the plugin cannot know what the track plays), DENSITY, the new pattern button and CLEAR. The new pattern button is an icon that sends `step.dice`. Its name, tooltip and icon are one of three directions, and `NEW_PATTERN` in `components/step-fx/new-pattern.ts` picks it: BLEND (two rings), SHUFFLE (crossing arrows) or NEW IDEA (a spark). SHUFFLE is the one in use. Each is called New pattern, because the action deals a fresh pattern and never reorders the painted steps. Under it each row has its on/off and name (one button), its 20 px row of steps, and on its line its amount (label, a 20 px dial and the value) and its option (a 20 px segmented control). Every row's settings show at once, because each is a host parameter. Painting follows `paintStep`, and the playing step is the amber column.
- **BUILD UPS** (`components/build-ups/`). At rest the picture scrolls as in SINGLE. Below the waveform, a 16 px map divides the run into four stages in the ratio 4:2:1:1, followed by the name of the selected hit. While a run plays the picture sweeps it once, from its first bar to the drop, with a line at each bar, over the same width as the four stages: `SpectrumView` reads `--hit-width` and `--map-gap` from `build-ups.css`, so each stage's sound lands above its part of the map and the picture's write head meets the map's amber head, which reaches the leading edge of DROP at the end of the last bar.

Every control that sets a host parameter carries `data-param` with its id. A sound radio also carries `data-bank-param` for the bank it sets with the pad. Each knob's accessible name is the parameter's name ("PITCH MIX"), so three MIX knobs never read alike.

### BUILD UPS controls

At 912 by 424 the frequency plot keeps 80 px. The waveform takes 24 px and the map takes 16 px, with 4 px between each row. The three panels are 184 px tall and 392, 224 and 256 px wide, with 8 px between them.

- **Sampler** (`sampler.tsx`). The header gives the bank number, name and kind. Each row gives the pad letter, name, duration or sync tempo, and two radios. Choosing ROLL or HIT sends the displayed bank index and pad index together. The BANK arrows change only the browsed bank. The checked radios, map and ROLL meter follow `build.rollSound` and `build.hitSound`. The four manual pads, ten manual roll rates, COLOR FX with its type menu and VOLUME remain available independently.
- **Build** (`build-ups-panel.tsx`, `build-run.tsx`). START BUILD shows the selected length at rest. The map and button count from the transport tick and the run's captured `startPpq` and `bars`, including the armed wait. Changing LENGTH during a run affects the next start. The fader and five meters show the maximum of the manual amount and `autoAmount` from `shared/build.ts`. Only moving the fader writes `build.amount`. The meter values follow `buildMacro`. STOP cancels. A landing flashes DROP and the hit name for a second. Only the engine's `dropped` flag shows the reminder to pull BUILD below 5 %.
- **Lever FX** (`lever-fx.tsx`). Each type menu sits above a momentary lever. Each HOLD changes presses into on/off toggles. `Main` keeps the three HOLD choices in UI state across mode changes. Releasing HOLD also releases an active lever. DROP NOW is the secondary button. START BUILD, DROP NOW, the manual pads, roll rates and unlatched levers share `momentary.tsx`. A press opens one host gesture, sends the active value, then sends zero and ends the gesture on release or cancellation.

### The spectrogram

`components/spectrogram/` draws the output's 64 bands as a log-frequency picture, 30 Hz at the bottom to 20 kHz at the top, with faint lines and labels at 100, 1k and 10k. The colours run from the display's black through the output's teal (`SIDE_TONES.output`) to near white, over -80 to -10 dB. They never touch amber.

- **The comparison is a ghost.** Where the output is quieter than the input, the input shows through in its grey-blue (`SIDE_TONES.input`), as strong as the cut is deep, from about 3 dB to all of it at 20. A low-pass leaves a grey ghost of the highs it took, a STEP gate a grey block above its cells, and a tape stop bends the lines down over their grey originals. Split and ghost were both built and shot on the same states (LP filter, full drive, crush, a diced STEP grid). The ghost won for three reasons. It keeps the full height, where split halves each picture's resolution. It draws the change where it happens, so nothing has to be compared across two pictures. And in STEP it marks each step's effect right above the step. What split showed better was energy the effect adds, such as drive's harmonics. The ghost shows that as more teal, and the scroll puts the before and after side by side.
- **What is wide turns lime.** Where the output's side rises toward its mid, the output's share of the pixel mixes toward `STEREO_TONE` (#a3e635) at the same level (`palette.ts` `stereoWeights`). There is none from 18 dB under the mid (a centred sound, WIDTH 0, a mix's faint width), three quarters with the side as loud as the mid, and all of it 6 dB over. So WIDTH 2 tints more than WIDTH 1, WIDTH 0 drains it, a hard pan tints even the kick, and AUTO sweeps it with the bar. The tint never goes over the input's ghost. A purple was tried first: mixed with the teal in sRGB it went grey-blue halfway, like the ghost. The lime sits on the teal's green side and stays green. The legend says STEREO beside OUT and IN.
- **In SINGLE the picture scrolls**, the newest frame at the right edge and 6 s across, so a knob turned shows before and after at once.
- **In STEP, while the transport plays, it sweeps.** The write head (amber) moves across the pattern at the transport's position and overwrites the last pass, and faint lines mark each step, a beat a shade darker. Each step's sound lands above its column of the grid. Stopped, nothing plays on the grid, so the picture scrolls.
- **The in/out strip** sits under the picture on the same columns, in the waveform style: the input above its centre line and the output below, peak and RMS body, on the meters' scale, with beat and bar lines.
- **With no input**, it says how to get sound: "Press Play: Effectista plays its demo loop through the effects" in the Standalone, "Play the track…" in a host.

**Performance.** WebKit's canvas is slow with many small fills or paths (`docs/implementation-notes.md`), so the picture is pixels. A frame paints only its new columns. A scroll moves each canvas with one `drawImage` onto itself, then writes the newest columns with one `putImageData` through a 64-column buffer. The sweep writes the columns it moved over. The strip is a handful of `fillRect`s a frame. `painter.ts` is the only code that draws. The geometry (rows to bands, levels to colours, scroll steps, sweep spans) is pure and tested in `geometry.test.ts` and `painter.test.ts`.

At 976 by 448 and device scale 2, the headless Chromium check measured 0.79 ms per scrolling frame and 0.21 ms per sweeping frame on average. The corresponding 95th percentiles were 1.1 ms and 0.3 ms. Two runs of the same build measured 0.38 and 0.79 ms, so these follow what else the Mac does. The current run is recorded in `ui/shots/report.json`.

Earlier measurements used the original 1000 by 640 window at device scale 2, over three runs. One frame, from its event to its last listener (the guard, the meters and the painter), costs 0.7 to 1.3 ms on average and 1.0 to 2.2 ms at the 95th percentile while scrolling. The scroll's full-canvas `drawImage` is most of that. Sweeping costs 0.1 ms. The main thread's whole work per animation frame while the mock plays is 0.8 to 1.1 ms. The budget is 4 ms. In the real WKWebView (`npm run shots:real`, whose clock steps in whole milliseconds) a real frame costs 0.30 ms on average while scrolling and 0.21 ms while sweeping, 1 ms at the 95th percentile, and the main thread works about 2.5 ms per animation frame while DEMO plays. So the painter keeps its single canvas; the double-width ring canvas moved by a CSS transform was not needed.

### The mock and the shots

Outside the plugin, the UI runs on the mock engine. The mock implements every command with the shared rules. Its spectrogram is a synthesized house loop (kick, clap, 16th hats, an off-beat bass with harmonics, a pad) and what the mode roughly does to it: every knob and modifier of the chain, each STEP row with its amount and option, MIX, OUTPUT and BYPASS. It keeps the loop's mid and side apart (the hats, the pad and the clap are wide, the kick and the bass mono), and the chain does to both what it does: WIDTH scales the side, PAN and AUTO move mid into side with the balance law, and the reverb is wide. The mock keeps what a picture over time needs, so reverb tails ring, STEP's ECHO and SINGLE's DELAY repeat in time (DELAY reads TIME seconds back at the mock's tempo, each repeat darker above 4 kHz) and a reversed run plays the frames before it backwards. `bridge/mock/engine.test.ts` checks that each of these moves the picture, and the direction of the main ones. URL options set its start: `?mode=step&preset=LO-FI&play=1&bpm=128&bypass=1&dice=7&set=drive.amount:0.8,drive.a:-0.5`.

`npm run shots` (run it from `ui/`) builds the UI, drives it in headless Chromium at 976 by 448 and at the 912 by 424 minimum, and writes numbered PNGs and `report.json` to `ui/shots/`. It audits every shot for the design rules (amber, the 4 px grid, contrast, clipping and scrollbars) and runs `scripts/checks/`:

- `checks/shell.mjs`: the header and the footer.
- `checks/bridge.mjs`: the page on a stand-in for `window.__JUCE__`.
- `checks/controls.mjs`: every host parameter has a visible element in its mode, whole inside the window and its clipping boxes and on top, at both sizes. The same goes for the grid's controls and every cell at 16 and 32 steps.
- `checks/spectrogram.mjs`: the frame time above. Also that the picture scrolls in from the right, that a low-pass turns the highs into the ghost, that BYPASS shows none, that WIDTH 0 drains the lime, WIDTH 2 spreads it past WIDTH 1 and a hard pan lights the lows, and that the sweep writes on the playing step's column.

Shots 10 to 32 cover SINGLE playing at rest and with LO-FI from the menu, each effect alone (its knob turned 3 s in), an effect off, STEP FX empty, diced, playing, painted while playing and at 32 steps, the preset menu, BYPASS, both modes at the minimum size, a modifier's tooltip, WIDTH from 1 to 2 (31), and DELAY turned up at its dotted 8th (32). Shots 33 to 38 show BUILD UPS fresh, playing at 64 % with a latched lever and a different roll, browsing the last demo bank at minimum size, manually dropped, and running from bar 6 at both sizes (`?mode=build&banks=demo&build=auto&bar=6`). The real-WebView shots 60 to 65 predate the stereo tint.

## Which build

Each build says which one it is: `<version> (N) · commit` (the version is `package.json`'s, and `plugin/CMakeLists.txt` must say the same), with `-dirty` when the checkout had uncommitted changes. N is the number of commits up to the commit built, and it is each bundle's `CFBundleVersion`. The commit goes in the `DiceFxCommit` key of each `Info.plist` and in the page's initialisation data. The header shows the build id beside the name from 1000 px, and the logo's tooltip shows it at any width.

## Names

`shared/product.json` holds the product's visible name, and nothing else does. It is Effectista. CMake reads it with `string(JSON)` for `PRODUCT_NAME`, which names the bundles, the plugin in a DAW, the AU and the Standalone's window. The tests and the host check get it from CMake too. The Node scripts read it through `shared/product.mjs`: the bundle paths, the `.pkg` and its texts (`{name}` in `plugin/installer/resources`), the host check's AU slot, the demos folder and the real-WebView harness. The UI reads it through `ui/src/domain/product.ts`, and `vite.config.ts` puts it in `index.html`'s title. The log goes to `~/Library/Logs/<name>/<name>.log`.

Renaming is changing `name` and adding the old one to `previous`. The internal ids never change, so saved sets keep loading: the codes `Stpa` and `Dcfx`, the bundle id `com.stepista.dicefx`, the state type `DiceFx`, the targets, `dice-fx`, `dfx_` and the preset ids. The installer finds an old bundle by that bundle id, whatever its name (`remove-previous.sh`). It moves the Standalone's `<old name>.settings` and an `<old name>` folder in Application Support to the new name, once and without overwriting (`migrate-data.sh`). `neverSay` lists other products' names that nothing visible may say either; nothing is ever moved from them.

Four checks fail on any visible text that says an old name, however it is written (an old name also counts hyphenated or joined, as in `dice-fx` and `DiceFX`). `ui/scripts/visible-names.test.mjs` (vitest) covers every string a UI source file can show, the page titles and the presets. `ui/scripts/checks/names.mjs` covers every shot of `npm run shots`: what it draws, its tooltips and accessible names, its title. `plugin/installer/tests/names.test.mjs` covers the installer's texts and choices. `verify-pkg.mjs` covers the finished `.pkg`: its file name, its title, choices and texts, and each bundle's name, `CFBundleName`, AU name and page title.

A fifth, `ui/scripts/prose-names.test.mjs` (vitest), fails on any doc or comment that writes an old name as words. The ids keep their spelling, and the dated reports in `docs/reports` stay as they were written.

## Installer

`npm run installer` builds `dist/<name>-<version>-macOS.pkg` (§ Names). It runs `npm run installer:test`, builds the UI and a universal plugin (arm64 and x86_64, macOS 11 or later), packages the VST3, the AU and the Standalone as installer choices, then expands the `.pkg` and checks it with `plugin/installer/verify-pkg.mjs`. The checks cover both architectures in every binary, each signature, `ui/dist` in each bundle, and this checkout's build id in each `Info.plist` and in each slice of each executable. Each preinstall removes the previous bundle, under any name it had, and the console user's development copy, and the Standalone's postinstall moves its settings from an old name. With `DICEFX_SIGN_APP`, `DICEFX_SIGN_INSTALLER` and `DICEFX_NOTARY_PROFILE` set, it signs, notarizes and staples the package.

## Host check

`npm run host:check` (`plugin/scripts/host-check.mjs`) checks the plugin as a DAW sees it, with no window and without Live. It builds the plugin and `DiceFxHostCheck` (`plugin/tools/host-check/HostCheck.cpp`), which loads the VST3 through JUCE's headless VST3 host, so the instance has no editor. At 44.1 and 48 kHz, in blocks of 512 and of 333, on a transport playing at 124 BPM, with every parameter moved through the host, it checks:

- the name, and stereo in and out;
- the 77 parameters against `params.json`, in order: each id's VST3 ParamID, its name and its default, and `bypass` as the host's bypass;
- the reported latency against PITCH's, and every delay below against the reported latency;
- where impulses come out: SINGLE at INIT, PITCH at +7 st, and STEP with GATE on the odd steps of a grid carried in the state, whose gated impulses must vanish. Through PITCH an impulse comes out as a short pulse whose phase the shifter turns, so the check takes the centre of its energy (within 0.4 samples of the latency);
- BYPASS through the host's bypass parameter, on and off with impulses in flight: every impulse lands on the latency, bypassed or not, and nothing lands anywhere else;
- a state round trip: every parameter off its default and a 32-step grid, restored by a fresh instance, which saves the same bytes;
- that the process owns no window, while the same count finds the Dock's.

Then it runs `auval -v aufx Dcfx Stpa` on the AU it built. auval only finds an AU in a Components folder, so the check installs the AU in `~/Library/Audio/Plug-Ins/Components` and puts back what was there, when it fails too. A lock in `~/Library/Caches/<name>/host-check` keeps two checks apart, and the next run undoes one that died half way. The check prints one table and exits 1 on any failure.
