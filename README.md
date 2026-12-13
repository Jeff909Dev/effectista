# Effectista

Turn a drum loop, bass line or synth part into a rhythmic variation, then build it up to the drop. Effectista combines an eight-effect chain, an eight-lane step sequencer that runs in time with your DAW, and BUILD UPS: one fader for the whole build, three lever FX, a DROP and a sampler of four-pad banks.

[Download Effectista for macOS](https://github.com/Jeff909Dev/effectista/releases/latest) · VST3, Audio Unit and Standalone · Apple silicon and Intel · macOS 11 or later

<img src="docs/images/step.png" width="800" alt="STEP FX running a 32-step pattern, with the spectrum aligned to the playing grid column">

## Try it on a track

1. Insert **Effectista** on an audio track and start playback. In the Standalone app, press **Play** to hear the built-in drum and bass loop.
2. Select **STEP FX**, choose a track type under **PATTERN FOR**, and click **New pattern** (the crossing arrows beside **DENSITY**). **DENSITY** controls how many steps are painted, and **CLEAR** empties the grid. Click or drag along a row to edit where Repeat, Reverse, Tape, Gate, Filter, Crush, Echo or Verb plays.
3. Switch to **SINGLE** for Pitch, Drive, Crush, Filter, Punch, Pan, Delay and Verb in series. Delay's **TIME** follows the song's tempo, from a 16th to a half note. Choose **WARM GLUE** or **DUB ECHO** for a starting point or double-click a knob to restore its default. Use **MIX** for parallel processing and **BYPASS** to compare.
4. Switch to **BUILD UPS** for the build to the drop, with the roll made from your own samples. In the bank display, pick the sound that rolls (**ROLL**) and the hit for the drop (**HIT**), from any bank. Press **START BUILD**: from the next bar the build runs on its own for **LENGTH** bars (4, 8, 16 or 32). The roll comes in on quarter notes, speeds up to 8ths and 16ths and ends on 32nds, rising from −18 dB to 0 dB, and in the last quarter everything pitches up by as much as an octave. A high-pass from 20 Hz to 2 kHz, a noise riser and the reverb rise with it. The button counts the bars left, the spectrum sweeps the build above its map, and at the end the drop fires your hit and everything resets. **DROP NOW** cuts it at the next bar. The **BUILD** fader does the same by hand or with automation, and the three levers pin one effect at full while you hold them (**HOLD** keeps them on).
5. Watch the spectrum while adjusting the effect. Grey-blue shows frequencies removed from the input. Lime marks stereo width. In STEP FX the spectrum sweeps across the same columns as the grid.

<img src="docs/images/single.png" width="800" alt="SINGLE mode with eight effect modules, the six-second spectrum and input and output meters">

<img src="docs/images/build-ups.png" width="800" alt="BUILD UPS in bar 6 of an 8-bar build: the 909 clap rolling at 1/8, the countdown to the drop and the spectrum sweeping above the build map">

The editor opens at 976 × 448 and can shrink to 912 × 424. The 77 host parameters support automation. Painted steps, pattern length and step rate are saved with the session. Effectista reports 120 ms of latency to the host for pitch processing, including when bypassed. Enable delay compensation for aligned playback.

## Your own sample banks

BUILD UPS ships with two banks synthesized in the plug-in: 909 FACTORY (CLAP, SNARE, OPEN HAT and CRASH) and BUILD FACTORY (NOISE RISER, SWEEP DOWN, SUB BOOM and REVERSE CRASH). To play your own samples, list them in `~/Library/Application Support/Effectista/banks.json`. Your banks come before the factory ones. The plug-in reads the WAV or AIFF files from your disk, only for the bank you look at and the roll and hit sounds, and never copies them.

```json
{"version":1,"banks":[{"name":"909 DRUMS","kind":"classic","pads":[
  {"name":"909 CLAP","path":"/path/to/clap.wav","bpm":null},
  {"name":"909 OPEN HAT","path":"/path/to/hat.wav","bpm":null},
  {"name":"909 RIDE","path":"/path/to/ride.wav","bpm":null},
  {"name":"SNARE ROLL","path":"/path/to/roll.wav","bpm":128}]}]}
```

`kind` is `classic`, `basic` or `complex`, and shows as the bank's tag. A pad with a `bpm` follows the song's tempo by playing faster or slower, like Re-Pitch in Live. Each pad plays up to 120 seconds.

## Install on macOS

Download the `.pkg` from [Releases](https://github.com/Jeff909Dev/effectista/releases/latest).

1. Open the Effectista installer (`.pkg`) with a double-click. It is signed with an Apple Developer ID and notarized by Apple, so macOS opens it without a warning.
2. Choose what to install (everything by default): the VST3, the AU and the Standalone app. It asks for your password.
3. If Live doesn't show it, rescan in **Settings → Plug-ins**. Effectista is listed under Plug-ins → Stepista. Logic Pro uses the Audio Unit.

The Standalone app works without a DAW: press Play and it runs its own drum and bass loop through the effects.

From 1.1.1 on, the package and every bundle in it are signed with a Developer ID and notarized by Apple. Installing over 1.0.0, which shipped under this plug-in's earlier name, removes its bundles and keeps the Standalone's settings. Saved sessions keep loading, because the plug-in's identifiers did not change.

To verify a download, put the package and `SHA256SUMS.txt` from the same release in one directory and run:

```sh
shasum -a 256 -c SHA256SUMS.txt
pkgutil --check-signature Effectista-*-macOS.pkg
```

For a signed release, the second command prints `signed by a developer certificate issued by Apple for distribution` and `Notarization: trusted by the Apple notary service`. A package changed after signing reads `package is invalid`.

Releases up to 1.1.0 are unsigned and carry a GitHub build attestation instead. Verify them with `gh attestation verify Effectista-*-macOS.pkg -R Jeff909Dev/effectista`. Releases up to 1.0.1 were built before the repository took its current name, so they need `-R Jeff909Dev/dice-fx`.

## Uninstall

Quit the host and remove the installed formats:

- `/Library/Audio/Plug-Ins/VST3/Effectista.vst3`
- `/Library/Audio/Plug-Ins/Components/Effectista.component`
- `/Applications/Effectista.app`

## Build and contribute

The C++ audio engine uses JUCE and Signalsmith Stretch. A bundled React editor displays the state and sends parameter changes. The build downloads JUCE at a fixed commit. [Build instructions](CONTRIBUTING.md) · [Third-party notices](plugin/third_party/README.md)

## License

Effectista is licensed under the [GNU Affero General Public License, version 3](LICENSE). Bundled dependencies retain their own license notices.
