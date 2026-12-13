// The bridge contract. Single source of truth for the JS <-> C++ seam and for every rule both
// sides implement. The C++ side mirrors these shapes by hand (plugin/src/domain/Params.h,
// StepFx.h, Spectrum.h, Presets.h and plugin/src/bridge/Contract.h); the mock engine in
// ui/src/bridge/mock/ mirrors the engine. Any change here is a change to both sides, and
// shared/golden/ pins the rules both run (docs/architecture.md § Contract).
//
// Transport: one JUCE native function and four events.
//   JS -> C++   window.__JUCE__ native function "dfx_command"(cmd: Command) -> Promise<CommandResult>
//   C++ -> JS   event "dfx_state"      payload EngineState    (full snapshot when it changes, coalesced to <= 30 Hz)
//   C++ -> JS   event "dfx_transport"  payload TransportTick  (30 Hz while the editor is open)
//   C++ -> JS   event "dfx_spectrum"   payload SpectrumFrame  (SPECTRUM_FPS while the editor is open)
//   C++ -> JS   event "dfx_hover"      payload HostHover      (where the mouse is while the plugin window is not key)

export const NATIVE_COMMAND = "dfx_command";
export const EVENT_STATE = "dfx_state";
export const EVENT_TRANSPORT = "dfx_transport";
export const EVENT_SPECTRUM = "dfx_spectrum";
export const EVENT_HOVER = "dfx_hover";

/**
 * Where the mouse is over the page, in its CSS pixels as clientX and clientY, while the plugin
 * window is not the key one: WebKit then gives the page no mouse move without a button, so no
 * pointerover and no :hover, and in Live the plugin window often is not key. The editor watches the
 * mouse itself (plugin/src/plugin/HoverRelay.h, MacSupport.mm) and the tooltips take it
 * (ui/src/components/overlay/tooltip-layer.tsx). Null: the mouse left. Outside the plugin, and in a
 * key window, none comes.
 */
export type HostHover = { x: number; y: number } | null;

// ---------------------------------------------------------------------------------------------
// Modes. The host's mode parameter selects SINGLE or STEP. build.on overrides either
// with BUILD UPS. Both sides of a transition process during MODE_XFADE_MS.

export const MODES = ["single", "step"] as const;
export type Mode = (typeof MODES)[number];
export const MODE_LABELS: Record<Mode | "build", string> = { single: "SINGLE", step: "STEP FX", build: "BUILD UPS" };
export const MODE_XFADE_MS = 10;

// ---------------------------------------------------------------------------------------------
// SINGLE: effects in series, in SINGLE_FX_KINDS order. Each has a main knob
// (`amount`) and two modifiers (`a`, `b`). The modifier defaults give the base response.
// A kind that is off passes its input untouched (with the plugin's constant latency, § Global).
//
// Per-sample processing follows plugin/src/audio/SingleChain.cpp and Dsp.h:
// - pitch: shifts by amount + a/100 semitones with Signalsmith Stretch
//   (presetDefault for two channels at the sample rate, setTransposeSemitones, no
//   formant or tonality option); b = MIX, a linear dry/wet of the shifted signal against the input
//   delayed to match. At amount 0 and a 0 the input passes as it is.
// - drive: the drive (tanh with gain compensation, knobShape q 4, crossfaded in so 0 is a
//   true bypass). a = TONE tilts the saturated signal before that crossfade: a first-order tilt
//   around 1 kHz, +-6 dB at the ends (+1 brighter: highs up, lows down), flat at 0, so TONE
//   colours the drive and does nothing at amount 0. b = MIX, a linear dry/wet of the stage.
// - crush: the crusher at knobShape(amount, 4) = c, its two halves weighed by a = RATE:
//   the sample-and-hold factor is 1 + 7 c min(1, 2 RATE) and the bit depth 16 - 12 c min(1, 2 (1 -
//   RATE)). RATE 0.5 (the default) gives both in full; 0 crushes bits only, 1
//   reduces the rate only. b = MIX, a linear dry/wet of the stage.
// - filter: the filter (negative amount: LP from 20 kHz down to 200 Hz, knobShape q 1.5;
//   positive: HP from 20 Hz up to 5 kHz, exponential; 0 is off).
//   a = RESO sets the SVF's Q = 0.7071 * 16^RESO,
//   so 0 (the default) is an inverse Q of 1.414 and 1 is Q 11.3. b = MOTION moves the cutoff by
//   +-2 b octaves along a sine of FX_LFO_BEATS beats on the transport (FX_LFO law below); the
//   filter stays off at amount 0 whatever MOTION is.
// - punch: the transient shaper (knobShape q 2, +-12 dB on the attacks). a = SPEED scales
//   its four envelope times by 4^(1 - 2 SPEED): 0.5 (the default) is the 0.5/30 ms fast
//   and 20/200 ms slow, 0 four times slower, 1 four times faster. b = SUSTAIN shapes the tail the
//   same way the amount shapes the attack: gain dB = b * clamp(-ratioDb, 0, 24), clamped to
//   +-12 dB, where ratioDb = 20 log10(fast / slow) is negative while the sound decays. 0 (the
//   default) leaves the tail unchanged.
// - pan: a = WIDTH first, mid/side: S is scaled by WIDTH (0 mono, 1 unchanged, 2 twice as wide).
//   Then the balance law at position p = clamp(amount + b * sin(2 pi phase), -1, 1):
//   gainL = p > 0 ? cos(p pi / 2) : 1 and gainR = p < 0 ? cos(-p pi / 2) : 1. b = AUTO is the depth
//   of that sine, one cycle per FX_LFO_BEATS (FX_LFO law below).
// - delay: a tempo-synced stereo delay as an insert, L to L and R to R. It is a send: each sample
//   sends amount * on * the signal (after PAN) into a line, and out = in + on * tap. Its echoes ring
//   on after the knob drops (a dub throw), and DELAY 0 with an empty line leaves the signal
//   bit-exact. a = TIME: the tap is DELAY_TIMES[a].beats at the tempo of the delayed timeline
//   (§ Global), in whole samples. The line holds DELAY_MAX_SECONDS (TIME 1/2 down to 30 BPM);
//   slower, the tap holds at the line's length. With no tempo it keeps the last. b = FEEDBACK: the
//   line takes back DELAY_FEEDBACK * FEEDBACK of its tap through a one-pole low-pass at
//   DELAY_DAMP_HZ, so the first echo is undamped and each repeat darker. A new time (TIME moved,
//   the tempo changed) never jumps: the tap crossfades linearly to it over DELAY_XFADE_MS, and a
//   change that arrives mid-fade waits for the fade to end. Off, once on's smoother falls under
//   1e-4 (-80 dB, 184 ms later), the return stops and the line empties, so turning it on again never
//   replays old echoes. A chain that starts (prepare, or back from STEP or BYPASS) has an empty
//   line and fades on in from 0, so its first echo fades in too.
// - verb: the shared reverb (juce::dsp::Reverb, 100 % wet, width 1) as an insert: out =
//   in + amount * reverb(in).
//   a = SIZE is roomSize and b = DAMP is damping.
//
// FX_LFO law: the sine's phase is (ppq mod FX_LFO_BEATS) / FX_LFO_BEATS, ppq being the transport's
// position at that sample (§ Transport). With the transport stopped the position holds, and so
// does the phase.
//
// Every knob reaches its target through a 20 ms smoother.

export const SINGLE_FX_KINDS = ["pitch", "drive", "crush", "filter", "punch", "pan", "delay", "verb"] as const;
export type SingleFxKind = (typeof SINGLE_FX_KINDS)[number];
/** SINGLE kinds added after the first release. PARAMS only appends, so their parameters follow STEP's (§ Host parameters). */
export const SINGLE_KINDS_AFTER_STEP = ["delay"] as const satisfies readonly SingleFxKind[];
/** One cycle of FILTER's MOTION and PAN's AUTO: a bar of 4/4. */
export const FX_LFO_BEATS = 4;

/** DELAY's TIME: each choice's label and its length in beats. TIME is an index into it. */
export const DELAY_TIMES = [
  { label: "1/16", beats: 0.25 },
  { label: "1/8T", beats: 1 / 3 },
  { label: "1/8", beats: 0.5 },
  { label: "3/16", beats: 0.75 },
  { label: "1/4", beats: 1 },
  { label: "3/8", beats: 1.5 },
  { label: "1/2", beats: 2 },
] as const;
/** The longest echo DELAY's line holds: TIME 1/2 at 30 BPM. */
export const DELAY_MAX_SECONDS = 4;
/** How long the tap takes to move to a new time. */
export const DELAY_XFADE_MS = 20;
/** The loop's gain at FEEDBACK 1, before the damping. */
export const DELAY_FEEDBACK = 0.9;
/** Where the one-pole on what the line takes back starts to cut. */
export const DELAY_DAMP_HZ = 4000;

/**
 * How a value reads: "%" shows 0..1 as 0..100 %; "bipolar" shows -1..+1 as -100..+100; "note" is an
 * index into DELAY_TIMES and reads as its label.
 */
export type Unit = "%" | "bipolar" | "st" | "ct" | "dB" | "x" | "note";

export type KnobSpec = {
  label: string;
  min: number;
  max: number;
  default: number;
  unit: Unit;
  /** The value moves in steps of this many units; 0 is continuous. */
  step: number;
};

/** A SINGLE kind: its module label, its main knob and its two modifiers. The engine mirrors this table (domain/Params.cpp). */
export type SingleFxSpec = { label: string; amount: KnobSpec; a: KnobSpec; b: KnobSpec };

const mixKnob: KnobSpec = { label: "MIX", min: 0, max: 1, default: 1, unit: "%", step: 0 };

export const SINGLE_FX_SPECS: Record<SingleFxKind, SingleFxSpec> = {
  pitch: {
    label: "PITCH",
    amount: { label: "PITCH", min: -12, max: 12, default: 0, unit: "st", step: 1 },
    a: { label: "FINE", min: -50, max: 50, default: 0, unit: "ct", step: 0 },
    b: mixKnob,
  },
  drive: {
    label: "DRIVE",
    amount: { label: "DRIVE", min: 0, max: 1, default: 0, unit: "%", step: 0 },
    a: { label: "TONE", min: -1, max: 1, default: 0, unit: "bipolar", step: 0 },
    b: mixKnob,
  },
  crush: {
    label: "CRUSH",
    amount: { label: "CRUSH", min: 0, max: 1, default: 0, unit: "%", step: 0 },
    a: { label: "RATE", min: 0, max: 1, default: 0.5, unit: "%", step: 0 },
    b: mixKnob,
  },
  filter: {
    label: "FILTER",
    amount: { label: "FILTER", min: -1, max: 1, default: 0, unit: "bipolar", step: 0 },
    a: { label: "RESO", min: 0, max: 1, default: 0, unit: "%", step: 0 },
    b: { label: "MOTION", min: 0, max: 1, default: 0, unit: "%", step: 0 },
  },
  punch: {
    label: "PUNCH",
    amount: { label: "PUNCH", min: -1, max: 1, default: 0, unit: "bipolar", step: 0 },
    a: { label: "SPEED", min: 0, max: 1, default: 0.5, unit: "%", step: 0 },
    b: { label: "SUSTAIN", min: -1, max: 1, default: 0, unit: "bipolar", step: 0 },
  },
  pan: {
    label: "PAN",
    amount: { label: "PAN", min: -1, max: 1, default: 0, unit: "bipolar", step: 0 },
    a: { label: "WIDTH", min: 0, max: 2, default: 1, unit: "x", step: 0 },
    b: { label: "AUTO", min: 0, max: 1, default: 0, unit: "%", step: 0 },
  },
  delay: {
    label: "DELAY",
    amount: { label: "DELAY", min: 0, max: 1, default: 0, unit: "%", step: 0 },
    a: { label: "TIME", min: 0, max: DELAY_TIMES.length - 1, default: 3, unit: "note", step: 1 },
    b: { label: "FEEDBACK", min: 0, max: 1, default: 0.4, unit: "%", step: 0 },
  },
  verb: {
    label: "VERB",
    amount: { label: "VERB", min: 0, max: 1, default: 0, unit: "%", step: 0 },
    a: { label: "SIZE", min: 0, max: 1, default: 0.72, unit: "%", step: 0 },
    b: { label: "DAMP", min: 0, max: 1, default: 0.45, unit: "%", step: 0 },
  },
};

/** One kind of the chain: on, its main knob and its two modifiers, in the units of its spec. */
export type SingleFxSlot = { on: boolean; amount: number; a: number; b: number };
export type SingleFx = Record<SingleFxKind, SingleFxSlot>;
export const SINGLE_SLOTS = ["on", "amount", "a", "b"] as const;
export type SingleSlot = (typeof SINGLE_SLOTS)[number];

// ---------------------------------------------------------------------------------------------
// STEP: tempo-synchronized effects on incoming audio. On the steps the user
// paints, the track repeats a slice, plays backwards, slows down or speeds up like tape, goes
// silent, or goes through a filter, a crusher, an echo throw or a reverb throw.
//
// The grid. The pattern is `steps` steps of STEP_RATE_BEATS[rate] beats, anchored to the
// transport: step g of the pattern starts at every ppq where floor(ppq / stepBeats) mod steps = g,
// the remainder taken positive, so a 16-step grid of 16ths repeats every bar from ppq 0 and runs
// back before it (a host's count-in plays the pattern's last steps; shared/golden/step-at.json).
// A run is a row's active steps that follow one another inside one repeat of the pattern. With the transport stopped the grid stays
// where it is and no run plays: the input passes as on a step without a row (echo and verb tails
// ring out).
//
// Repeat, reverse and tape
// read a capture of the incoming audio, STEP_CAPTURE_SECONDS long; i is the sample's place in its
// run (counted from the run's first sample, at the sample's ppq) and n the run's length in
// samples. Each read is in samples relative to the run's first sample and is never later than i,
// so nothing reads ahead of the input:
// - repeat: plays the run's first SLICE over and over as it arrives: sample i plays i - j, j being
//   where its slice started. Slice k starts where the transport crosses k SLICEs after the run's
//   first sample, so a slice is never a sample's remainder of the run and a tempo change keeps the
//   slices in time; at a whole number of samples per slice, sample i plays i mod slice;
// - reverse: plays backwards what was captured before the run: sample i plays -1 - i, so the run
//   starts where the input was and runs back through the n samples before it;
// - tape STOP: slows down what arrives, the speed falling evenly from 1 to 0 over the run: sample
//   i plays i - i^2 / (2n);
// - tape START: speeds up from a stop, the speed rising evenly from 0 to 1: sample i plays
//   i^2 / (2n). The read head accelerates along a quadratic curve
//   and reads only the past: it starts on the input, where the run begins, and ends n/2 behind
//   it, from where the 3 ms crossfade below takes the output back to the input. Of the laws that
//   read no future, it is the only one that starts at the input with no jump, which a STOP and a
//   repeat also do;
// - a run the transport enters part-way (a start or a loop jump lands in it) starts where it
//   lands: i counts from there and n is what is left of the run;
// - a read before the capture's start, or before the plugin started, reads silence;
// - a step plays one of the three at most: tape before reverse before repeat (normalizeStepFx and
//   paintStep in shared/step-fx.ts).
// Every jump in where the output reads crossfades over STEP_FX_XFADE_MS, the old place carrying
// on under the new one.
//
// Processing after the read head:
// - filter: a resonant TPT SVF (Q 2), LP from 20 kHz down to 200 Hz at AMOUNT 1 or HP from 20 Hz
//   up to 5 kHz, exponential;
// - crush: the crush at AMOUNT;
// - gate: the signal at 1 - DEPTH;
// - echo: what plays on the run, before the gate, goes into a delay of TIME (a 16th, an 8th or a
//   dotted 8th) with feedback 0.75 * FEEDBACK, damped above 4 kHz. The echoes ring on after it.
//   As in SINGLE DELAY, a TIME or tempo change crossfades the tap linearly over DELAY_XFADE_MS.
//   The most recent change during a fade takes effect when the fade ends.
// - verb: what plays on the run, before the gate, sends SEND into a reverb with the shared
//   reverb settings (roomSize 0.72, damping 0.45, 100 % wet), whose return is added; its tail
//   rings on after it.
// Each of the five comes in over the STEP_FX_XFADE_MS before its run and goes over the run's last
// STEP_FX_XFADE_MS, so a gate is silent from the step's edge and the step after it keeps its attack.
// The echo's 2 s buffer and the capture are reserved in prepareToPlay.

/** The rows of the grid, in order. The first three move where the output reads; the others process it. */
export const STEP_FX_KINDS = ["repeat", "reverse", "tape", "gate", "filter", "crush", "echo", "verb"] as const;
export type StepFxKind = (typeof STEP_FX_KINDS)[number];
/** The kinds that move where the output reads, by precedence: a step plays the first of them. */
export const STEP_FX_POSITION_KINDS = ["tape", "reverse", "repeat"] as const satisfies readonly StepFxKind[];
/** The rows that have an amount, and those that have an option (a test pins both against STEP_FX_SPECS). */
export const STEP_AMOUNT_KINDS = ["gate", "filter", "crush", "echo", "verb"] as const satisfies readonly StepFxKind[];
export const STEP_OPTION_KINDS = ["repeat", "tape", "filter", "echo"] as const satisfies readonly StepFxKind[];

export const STEP_COUNTS = [16, 32] as const;
export type StepCount = (typeof STEP_COUNTS)[number];
/** A step's length: an 8th, a 16th or a 32nd note. 16 steps of a 16th are one bar. */
export const STEP_RATES = ["1/8", "1/16", "1/32"] as const;
export type StepRate = (typeof STEP_RATES)[number];
export const STEP_RATE_BEATS: Record<StepRate, number> = { "1/8": 0.5, "1/16": 0.25, "1/32": 0.125 };
/** Every jump and every effect's edge crossfades over this long, so no step clicks. */
export const STEP_FX_XFADE_MS = 3;
/** How much incoming audio the capture keeps: the longest run (32 steps of an 8th, 16 beats) at 60 BPM, and more. */
export const STEP_CAPTURE_SECONDS = 20;

/**
 * A row's controls: an amount 0..1 (null: the row has none) and a choice among `options` (empty:
 * none), `option` being the default's index. The engine mirrors this table (domain/StepFx.cpp).
 */
export type StepFxSpec = {
  label: string;
  amount: { label: string; default: number } | null;
  optionLabel: string | null;
  options: readonly string[];
  option: number;
};
export const STEP_FX_SPECS: Record<StepFxKind, StepFxSpec> = {
  repeat: { label: "REPEAT", amount: null, optionLabel: "SLICE", options: ["1/16", "1/32", "1/64"], option: 1 },
  reverse: { label: "REVERSE", amount: null, optionLabel: null, options: [], option: 0 },
  tape: { label: "TAPE", amount: null, optionLabel: "MODE", options: ["STOP", "START"], option: 0 },
  gate: { label: "GATE", amount: { label: "DEPTH", default: 1 }, optionLabel: null, options: [], option: 0 },
  filter: { label: "FILTER", amount: { label: "AMOUNT", default: 0.6 }, optionLabel: "TYPE", options: ["LP", "HP"], option: 0 },
  crush: { label: "CRUSH", amount: { label: "AMOUNT", default: 0.6 }, optionLabel: null, options: [], option: 0 },
  echo: { label: "ECHO", amount: { label: "FEEDBACK", default: 0.45 }, optionLabel: "TIME", options: ["1/16", "1/8", "3/16"], option: 2 },
  verb: { label: "VERB", amount: { label: "SEND", default: 0.4 }, optionLabel: null, options: [], option: 0 },
};
/** SLICE's and TIME's options in beats. */
export const STEP_REPEAT_SLICE_BEATS = [0.25, 0.125, 0.0625] as const;
export const STEP_ECHO_TIME_BEATS = [0.25, 0.5, 0.75] as const;

export type StepFxRow = {
  /** Off: the row plays nothing, its steps kept. */
  on: boolean;
  /** The active steps, ascending and distinct, each under StepFx.steps. */
  steps: number[];
  /** 0..1; 0 when the kind has no amount. */
  amount: number;
  /** An index into STEP_FX_SPECS[kind].options; 0 when it has none. */
  option: number;
};

/**
 * The whole step grid as the UI draws it. Each row's on, amount and option are host parameters
 * (step.<kind>.on | amount | option, set with param.set); the steps, `steps` and `rate` are the
 * grid, saved in the plugin's state and set with step.setGrid. Never automatable.
 */
export type StepFx = {
  steps: StepCount;
  rate: StepRate;
  rows: Record<StepFxKind, StepFxRow>;
};

/** What step.setGrid sends: the part of StepFx that is not a host parameter. */
export type StepGrid = {
  steps: StepCount;
  rate: StepRate;
  rows: Record<StepFxKind, number[]>;
};

/**
 * The dice's role groups, which weigh the kinds it deals (STEP_DICE_WEIGHTS in
 * shared/step-fx.ts): the bass group never gets an echo or a verb. The plugin does not know what the
 * track plays, so the dice asks.
 */
export const GROUP_IDS = ["drums", "bass", "music", "vocal", "fx"] as const;
export type GroupId = (typeof GROUP_IDS)[number];

// ---------------------------------------------------------------------------------------------
// Global.
// - mix: a linear dry/wet of the whole mode's output against the input delayed to match; 1 (the
//   default) is all wet.
// - output: a gain in dB after the mix, -24..+12.
// - bypass: the host's bypass (getBypassParameter): the output is the input, delayed by the
//   plugin's latency, crossfading over MODE_XFADE_MS when it changes. Echo and verb tails are cut.
// - Latency: the plugin always reports PITCH's latency (the shifter's inputLatency() +
//   outputLatency() at the sample rate, about 120 ms with presetDefault) with setLatencySamples
//   in prepareToPlay, and delays every path to match: the
//   dry of every MIX, a kind that is off, STEP and bypass. A latency that moved with a parameter
//   would make the host re-align the track mid-song (Live clicks or gaps), and STEP's grid has to
//   stay where the host's delay compensation puts it, so it never moves. Every effect acts on the
//   input's timeline (the ppq of the input sample) and the result is delayed as a whole.

export const OUTPUT_DB = { min: -24, max: 12 } as const;

export type GlobalParams = {
  /** 0..1 dry/wet. */
  mix: number;
  /** dB, OUTPUT_DB. */
  output: number;
  bypass: boolean;
};

// ---------------------------------------------------------------------------------------------
// Host parameters (APVTS). Every knob, toggle and modifier, the mode, mix, output and bypass, and
// each step row's on, amount and option. PARAMS lists them in the order they are added to the
// layout, which is the host's parameter order: never reorder it or rename an id, only append. So
// the order is the globals, the SINGLE kinds of the first release, the STEP rows, then the SINGLE
// kinds added since (SINGLE_KINDS_AFTER_STEP), each kind's on, amount, a and b.
// The first 53 ids keep AU version 1. The next 19 use version 2 and the five after sampler.volume use version 3. Values cross the bridge in the units of their spec (plain values):
// a bool is 0 or 1, a choice its index.

export type SingleParamId = `${SingleFxKind}.${SingleSlot}`;
export type StepParamId =
  | `step.${StepFxKind}.on`
  | `step.${(typeof STEP_AMOUNT_KINDS)[number]}.amount`
  | `step.${(typeof STEP_OPTION_KINDS)[number]}.option`;
export type GlobalParamId = "mode" | "mix" | "output" | "bypass";

// ---------------------------------------------------------------------------------------------
// BUILD UPS. All controls follow the same sample as the delayed input. Enter and leave over
// MODE_XFADE_MS. Stopped modes lose their tails. At rest the delayed bits pass unchanged.
// START BUILD toggles on rising edges. Count the armed wait as running. Capture LENGTH
// in bars at the edge and start at the next strictly later 4-beat bar, or the current
// ppq when stopped. Auto progress is clamp((ppq - startPpq) / (4 * bars)). At the end
// fire the drop, clear auto and never latch. STOP cancels even a pending drop and fades
// auto linearly to zero in 50 ms. autoPressed is the button, auto is the delayed run.
// buildMacro(b) in shared/build.ts uses max(amount smoothed over 20 ms, auto progress):
// - Signalsmith PITCH shifts 12 clamp(4b - 3)^2 semitones, sleeping at zero, latency unchanged.
// - Add ROLL before the filter. Silent below .02, then 1/2/4/8 hits per beat from
//   .02/.5/.75/.875, at -18 + 18b dB plus VOLUME. While playing,
//   restart rollSound at delayed ppq multiples of 1/rate with a 2 ms fade of the old
//   read. Multiply its BPM speed by 2^(macro pitch / 12), independent of PITCH UP.
//   The macro never gates the input.
// - TPT HPF (k=1) at 20 * 100^b Hz, bypassed at zero.
// - ROLL UP alone gates the second half of each quarter-beat cycle, edges smoothed 2 ms.
// - Add fixed-seed Mulberry32 white noise through a TPT band-pass (k=.7, 400 * 20^n Hz),
//   at .25 n^2 RMS, n = clamp((b - .25) / .75). All clamps here are to [0,1].
// - Send .6 b^2 to a dedicated stereo reverb (room .85, damping .3, fully wet), add its
//   return, then SPIRAL, then the sampler bus, then the usual MIX and OUTPUT.
//
// A held lever raises its contribution through a 20 ms smoother. Take the maximum per type,
// never the sum. NOISE and FILTER reach 1, REVERB .6, ROLL 1 at 4 cycles/beat, PITCH +12.
// SPIRAL sends the build output to a stereo echo, adding the return. Tap 1/4 beat on press,
// halved each elapsed beat to 1/32, with DelayTap crossfades. Feedback .8 through a 4 kHz
// one-pole. Release fades the send, allowing the line to ring out.
//
// DROP NOW arms on a rising edge and lands at the next strictly later 4-beat bar
// (immediately when stopped). End any run there. Every landing triggers hitSound on
// that sample, with BPM sync and VOLUME, outside COLOR and the manual pad retrigger.
// Fade build effects and tails to dry in 10 ms. Only manual drops with the fader at
// or above .05 latch dropped and suppress macro and levers until it falls below .05.
// Manual pads remain available.
// Pads A..D are independent one-shots. A rising edge restarts the corresponding sample at
// frame zero, fading the previous read over 2 ms. Linear interpolation at host BPM / pad BPM,
// or unity when bpm is null. Changing banks stops the voices. While playing, SAMPLE ROLL
// repeats the last trigger on multiples of r beats, strictly after engagement (OFF disables).
// Smooth COLOR c for 20 ms. FILTER uses LP 20000 * .01^(-c) for negative c, HP 20 * 1000^c
// for positive c, bypass at zero. PITCH multiplies playback speed by 2^c. Negative DECAY
// multiplies each voice by exp(-ageSeconds / (2 * .02^(-c))). Positive SWING delays every
// second retrigger by c*r/3 beats. ECHO sends |c| to a .75 beat echo with .5 feedback.
// SPACE sends |c| to the build reverb. Volume in dB. Add the bus after the build effects.
// BANK selects a zero-based index, clamped to the last bank for playback only. Four pads
// per bank. User banks precede 909 FACTORY (CLAP, SNARE, OPEN HAT, CRASH) and BUILD FACTORY
// (NOISE RISER, SWEEP DOWN, SUB BOOM, REVERSE CRASH). The mock's ?banks=demo substitutes
// 11 user banks with design labels only.
// Read ~/Library/Application Support/<product name>/banks.json at construction. Version 1
// contains banks with name, kind and four {name, path (absolute), bpm (nullable)} pads.
// Reserve two of the 64 indices for factory synthesis at prepare. Decode the browsed bank and
// independently the roll and hit pads (WAV/AIFF, at most 120 s, resampled to engine rate) on a worker. Missing,
// unreadable and pending pads are silent and report loaded=false. No paths cross the bridge.
// 909 FACTORY uses noise bursts, pitched bodies and metallic square waves. BUILD FACTORY
// has a 4 s rising band-pass, 2 s falling noise, a 1.5 s sine from 50 to 35 Hz and the
// reversed 909 crash. All synthesis uses fixed seeds.
//
// BUILD UPS takes precedence over the two-position mode parameter. Its saved normalized
// automation stays intact. The UI sees both the effective mode and the underlying baseMode.
// START BUILD, DROP and the four pads are momentary: send 1 on press and 0 on release.
export const LEVER_TYPES = ["NOISE UP", "FILTER UP", "SPIRAL UP", "REVERB UP", "ROLL UP", "PITCH UP"] as const;
export const ROLL_RATES = ["OFF", "1/8", "1/4", "1/2", "1", "2", "1/6", "1/3", "2/3", "3/4", "4"] as const;
export const COLOR_TYPES = ["FILTER", "PITCH", "DECAY", "SWING", "ECHO", "SPACE"] as const;
export const BUILD_LENGTHS = ["4", "8", "16", "32"] as const;
export const PAD_IDS = ["a", "b", "c", "d"] as const;
export type BuildParamId =
  | `build.${"on" | "amount" | "length" | "drop"}`
  | "build.auto"
  | `build.${"roll" | "hit"}.${"bank" | "pad"}`
  | `build.lever${1 | 2 | 3}.${"on" | "type"}`
  | `sampler.${"bank" | "roll" | "color" | "colorType" | "volume"}`
  | `sampler.pad.${(typeof PAD_IDS)[number]}`;
export type ParamId = GlobalParamId | SingleParamId | StepParamId | BuildParamId;

export type Pad = { name: string; seconds: number; bpm: number | null; loaded: boolean };
export type Bank = { name: string; kind: "classic" | "basic" | "complex"; source: "user" | "factory"; pads: Pad[] };
export type BuildSound = { bank: number; pad: number; name: string; loaded: boolean };
export type BuildState = {
  autoPressed: boolean;
  auto: { running: boolean; startPpq: number; bars: number };
  rollSound: BuildSound;
  hitSound: BuildSound;
  on: boolean;
  amount: number;
  length: number;
  drop: boolean;
  levers: { on: boolean; type: number }[];
  bank: number;
  pads: boolean[];
  roll: number;
  color: number;
  colorType: number;
  volume: number;
  dropped: boolean;
  banks: Bank[];
  bankIndex: number;
};

type ParamDefinition =
  | { id: ParamId; name: string; type: "int"; min: number; max: number; step: 1; default: number }
  | { id: ParamId; name: string; type: "float"; min: number; max: number; default: number; step: number; unit: Unit }
  | { id: ParamId; name: string; type: "bool"; default: 0 | 1 }
  | { id: ParamId; name: string; type: "choice"; choices: readonly string[]; default: number };

export type ParamSpec = ParamDefinition & { version: number };

function knobParam(id: ParamId, name: string, k: KnobSpec): ParamDefinition {
  return { id, name, type: "float", min: k.min, max: k.max, default: k.default, step: k.step, unit: k.unit };
}

/** A SINGLE kind's on, amount, a and b. */
function singleParams(kind: SingleFxKind): ParamDefinition[] {
  const spec = SINGLE_FX_SPECS[kind];
  return [
    { id: `${kind}.on`, name: `${spec.label} ON`, type: "bool", default: 1 },
    knobParam(`${kind}.amount`, spec.label, spec.amount),
    knobParam(`${kind}.a`, `${spec.label} ${spec.a.label}`, spec.a),
    knobParam(`${kind}.b`, `${spec.label} ${spec.b.label}`, spec.b),
  ];
}

function buildParams(): readonly ParamSpec[] {
  const afterStep: readonly SingleFxKind[] = SINGLE_KINDS_AFTER_STEP;
  const out: ParamDefinition[] = [
    { id: "mode", name: "MODE", type: "choice", choices: MODES.map((m) => MODE_LABELS[m]), default: 0 },
    { id: "mix", name: "MIX", type: "float", min: 0, max: 1, default: 1, step: 0, unit: "%" },
    { id: "output", name: "OUTPUT", type: "float", min: OUTPUT_DB.min, max: OUTPUT_DB.max, default: 0, step: 0, unit: "dB" },
    { id: "bypass", name: "BYPASS", type: "bool", default: 0 },
    ...SINGLE_FX_KINDS.filter((kind) => !afterStep.includes(kind)).flatMap(singleParams),
  ];
  for (const kind of STEP_FX_KINDS) {
    const spec = STEP_FX_SPECS[kind];
    out.push({ id: `step.${kind}.on`, name: `STEP ${spec.label} ON`, type: "bool", default: 1 });
    if (spec.amount) out.push({ id: `step.${kind}.amount` as ParamId, name: `STEP ${spec.label} ${spec.amount.label}`, type: "float", min: 0, max: 1, default: spec.amount.default, step: 0, unit: "%" });
    if (spec.options.length) out.push({ id: `step.${kind}.option` as ParamId, name: `STEP ${spec.label} ${spec.optionLabel ?? ""}`.trimEnd(), type: "choice", choices: spec.options, default: spec.option });
  }
  const build: ParamDefinition[] = [
    { id: "build.on", name: "BUILD UPS", type: "bool", default: 0 },
    { id: "build.amount", name: "BUILD", type: "float", min: 0, max: 1, default: 0, step: 0, unit: "%" },
    { id: "build.length", name: "BUILD LENGTH", type: "choice", choices: BUILD_LENGTHS, default: 1 },
    { id: "build.drop", name: "DROP", type: "bool", default: 0 },
  ];
  const levers = [1, 2, 3] as const;
  for (const i of levers) build.push({ id: `build.lever${i}.on`, name: `LEVER ${i}`, type: "bool", default: 0 });
  for (const i of levers) build.push({ id: `build.lever${i}.type`, name: `LEVER ${i} TYPE`, type: "choice", choices: LEVER_TYPES, default: i - 1 });
  build.push({ id: "sampler.bank", name: "BANK", type: "int", min: 0, max: 63, default: 0, step: 1 });
  for (const pad of PAD_IDS) build.push({ id: `sampler.pad.${pad}`, name: `PAD ${pad.toUpperCase()}`, type: "bool", default: 0 });
  build.push(
    { id: "sampler.roll", name: "SAMPLE ROLL", type: "choice", choices: ROLL_RATES, default: 0 },
    { id: "sampler.color", name: "COLOR FX", type: "float", min: -1, max: 1, default: 0, step: 0, unit: "bipolar" },
    { id: "sampler.colorType", name: "COLOR FX TYPE", type: "choice", choices: COLOR_TYPES, default: 0 },
    { id: "sampler.volume", name: "SAMPLER VOLUME", type: "float", min: -40, max: 6, default: 0, step: 0, unit: "dB" },
  );
  return [
    ...[...out, ...afterStep.flatMap(singleParams)].map((p) => ({ ...p, version: 1 })),
    ...build.map((p) => ({ ...p, version: 2 })),
    { id: "build.auto", name: "START BUILD", type: "bool", default: 0, version: 3 },
    { id: "build.roll.bank", name: "ROLL BANK", type: "int", min: 0, max: 63, default: 0, step: 1, version: 3 },
    { id: "build.roll.pad", name: "ROLL SOUND", type: "choice", choices: ["A", "B", "C", "D"], default: 0, version: 3 },
    { id: "build.hit.bank", name: "HIT BANK", type: "int", min: 0, max: 63, default: 0, step: 1, version: 3 },
    { id: "build.hit.pad", name: "DROP HIT", type: "choice", choices: ["A", "B", "C", "D"], default: 3, version: 3 },
  ];
}

/** Every host parameter, in host order. */
export const PARAMS: readonly ParamSpec[] = buildParams();
export const PARAM_IDS: readonly ParamId[] = PARAMS.map((p) => p.id);

export const PARAM_BY_ID: ReadonlyMap<string, ParamSpec> = new Map(PARAMS.map((p) => [p.id, p]));

/**
 * What the engine keeps of a param.set: a float clamped to its range and, with a step, rounded
 * half up to it; a bool 1 from 0.5 up, else 0; a choice rounded half up and clamped to its
 * indices (shared/golden/param-set.json). Rounding is floor(x + 0.5) on both sides.
 */
export function paramValue(spec: ParamSpec, value: number): number {
  switch (spec.type) {
    case "bool":
      return value >= 0.5 ? 1 : 0;
    case "choice":
      return Math.min(spec.choices.length - 1, Math.max(0, Math.floor(value + 0.5)));
    case "int":
    case "float": {
      const clamped = Math.min(spec.max, Math.max(spec.min, value));
      return spec.step > 0 ? Math.min(spec.max, Math.max(spec.min, spec.min + Math.floor((clamped - spec.min) / spec.step + 0.5) * spec.step)) : clamped;
    }
  }
}

/** param.set's parse: the value paramValue keeps, or why the command is rejected. */
export function keepParam(id: string, value: unknown): { ok: true; id: ParamId; value: number } | { ok: false; error: string } {
  const spec = PARAM_BY_ID.get(id);
  if (!spec) return { ok: false, error: `Unknown parameter ${id}` };
  if (typeof value !== "number" || !Number.isFinite(value)) return { ok: false, error: "param.set needs a finite value" };
  return { ok: true, id: spec.id, value: paramValue(spec, value) };
}

// ---------------------------------------------------------------------------------------------
// Presets. shared/presets.json is the factory list, read by both sides (the engine as
// BinaryData). A preset sets the SINGLE chain and nothing else: each kind's on, amount, a and b,
// what it leaves out taking its default. "INIT" sets every effect to its neutral settings
// and loads on a fresh instance (shared/golden/presets.json).

export const DEFAULT_PRESET = "INIT";
export type PresetFile = { presets: Preset[] };
export type Preset = { name: string; description: string; single: Partial<Record<SingleFxKind, Partial<SingleFxSlot>>> };

/** The preset menu's line: the last preset loaded, and whether the chain has moved from it since. */
export type PresetState = { name: string; modified: boolean };

// ---------------------------------------------------------------------------------------------
// The spectrogram. While the editor is open the engine analyses the input (before the mode, delayed
// by the plugin's latency so it lines up with the output) and the output (after output gain) and
// sends a SpectrumFrame SPECTRUM_FPS times a second.
// - Bands: SPECTRUM_BANDS log-spaced bands from SPECTRUM_MIN_HZ to SPECTRUM_MAX_HZ: band k covers
//   [edge k, edge k+1) with edge k = SPECTRUM_MIN_HZ * (SPECTRUM_MAX_HZ / SPECTRUM_MIN_HZ)^(k / SPECTRUM_BANDS)
//   (spectrumEdges in shared/spectrum.ts, shared/golden/spectrum-bands.json).
// - Analysis: the latest N samples of the mono sum (L + R) / 2, N the smallest power of two at or
//   over SPECTRUM_WINDOW_SECONDS * sample rate (4096 at 44.1 and 48 kHz), a Hann window w, X its FFT.
//   A band's power is 4 / (N * sum of w^2) times the sum of |X_j|^2 over the bins j whose centre
//   j * rate / N is in the band, so a full-scale sine inside one band reads 0 dB. A band with no
//   bin centre in it (the low ones) takes the bin whose centre is nearest its geometric centre.
// - Level: spectrumDb(power) = 10 log10(power), rounded half up (floor(x + 0.5)) to a whole dB
//   and clamped to SPECTRUM_DB (shared/golden/spectrum-db.json). Silence reads the floor, and so
//   does a band above the Nyquist frequency (none at 44.1 kHz and up).
// - side (optional, additive): the same bands of the side, (L - R) / 2, by the same window and
//   law. The mid barely moves under PAN and WIDTH (WIDTH leaves it, a pan only dips it), so the
//   side is where they show: centred mono has none, a sound panned hard to one side has as much
//   as its mid, and WIDTH scales it (0 none, 2 twice as wide, 6 dB more). The engine sends it on
//   both sides of every frame; the UI tints the output where its side rises toward its mid.
// - The waveform columns: min, max (both sides, signed) and rms (both sides together) of the
//   samples since the last frame, for the in/out strip and the footer's meters (levelDb in
//   shared/meter.ts). A frame with no new samples (the host stopped calling processBlock) has
//   min = max = rms = 0.
// - ppq (optional): the transport position, on the input's timeline, that the analysed output
//   window's centre played at: the ppq of the delayed timeline (§ Transport) N/2 samples before
//   its newest sample, in beats. With a steady transport that is the block's ppq minus the
//   plugin's latency and half the window; across a loop jump it is still where that sample
//   played. The UI places each STEP column with it, so a step's effect lands on the grid's column
//   for that step. A frame without it (before anything played) is placed by the transport tick's
//   clock less half the window. For the two sides to line up in time, the input is analysed from
//   the dry path already delayed by the plugin's latency (the one MIX uses).

export const SPECTRUM_BANDS = 64;
export const SPECTRUM_MIN_HZ = 30;
export const SPECTRUM_MAX_HZ = 20000;
export const SPECTRUM_FPS = 30;
export const SPECTRUM_WINDOW_SECONDS = 0.085;
export const SPECTRUM_DB = { floor: -90, ceil: 0 } as const;

export type SpectrumSide = {
  /** SPECTRUM_BANDS levels in dB, SPECTRUM_DB, whole numbers, lowest band first: the mid, (L + R) / 2. */
  bands: number[];
  /** The side, (L - R) / 2, on the same bands and in the same dB. Optional: a frame without it draws no stereo tint. */
  side?: number[];
  min: number;
  max: number;
  rms: number;
};

export type SpectrumFrame = { input: SpectrumSide; output: SpectrumSide; ppq?: number };

/** The meters' floor: anything quieter is silence. */
export const LEVEL_FLOOR_DB = -60;

// ---------------------------------------------------------------------------------------------
// Transport. Inside a host, the host's ppq and tempo drive the grid and the LFOs; a host that
// gives none (and the Standalone) uses the internal clock at internalBpm, started and stopped from
// the UI. Stopped, the internal clock sits at ppq 0, so a play starts on the grid's first step.
// The Standalone has no audio input: its input is DEMO, a drum and bass loop synthesized in code
// at the internal clock's tempo, playing while the clock plays (no third-party audio anywhere).
// What the page shows is what plays now. Every path plays the plugin's latency after its input, and
// a host's delay compensation lines the delayed output up with the song (the Standalone plays it
// as it comes), so what the user hears is the delayed timeline: each sample's transport as it arrived,
// the latency later. The tick reports that timeline, so the grid lights the step that sounds; at
// 124 BPM the latency is a whole 16th, and the input's transport would light the next one.

export type TransportSource = "host" | "internal";
export const INTERNAL_BPM = { min: 40, max: 240, default: 124 } as const;

export type TransportTick = {
  /** Where the output plays, in quarter notes: the delayed timeline's ppq at the last block's first sample. */
  ppq: number;
  /** The host's or the internal clock's tempo now. */
  bpm: number;
  /** Whether the output plays the transport: the delayed timeline's play state there. */
  playing: boolean;
  source: TransportSource;
};

// ---------------------------------------------------------------------------------------------
// The engine's state, which the UI only draws. Sent whole on ui.ready and after every change.

export type EngineState = {
  version: 1;
  mode: Mode | "build";
  baseMode: Mode;
  build: BuildState;
  single: SingleFx;
  /** The grid with each row's on, amount and option from its parameters. */
  step: StepFx;
  global: GlobalParams;
  preset: PresetState;
  /** The internal clock's tempo, used when the host gives none. Saved with the state; not a host parameter. */
  internalBpm: number;
  /** The last transport the audio thread saw; the 30 Hz TransportTick is fresher. */
  transport: { source: TransportSource; bpm: number; playing: boolean };
  /** Whether this is the Standalone, whose input is DEMO. */
  standalone: boolean;
};

// ---------------------------------------------------------------------------------------------
// Commands. Every command resolves, never rejects: { ok: true } or { ok: false, error }.

export type Command =
  /** The page is ready: the engine sends the whole EngineState. */
  | { type: "ui.ready" }
  /** A host parameter in its spec's units (paramValue keeps what it may). Notifies the host. */
  | { type: "param.set"; id: ParamId; value: number }
  /** A knob drag, a toggle click or a wheel gesture starts (begin) or ends: the host records automation between the two. */
  | { type: "param.gesture"; id: ParamId; begin: boolean }
  /** The grid, normalized as normalizeStepFx does (shared/golden/step-fx-normalize.json). */
  | { type: "step.setGrid"; grid: StepGrid }
  /**
   * diceStepFx(seed, density, the current StepFx, group): sets the grid and the parameters of every
   * row (every row on, and the amount and option of each kind it deals), as one host gesture.
   */
  | { type: "step.dice"; seed: number; density: number; group: GroupId }
  /** Loads a factory preset by name: every SINGLE parameter, as one host gesture. */
  | { type: "preset.load"; name: string }
  /** The internal clock (Standalone, or a host without a playhead). */
  | { type: "transport.setPlaying"; playing: boolean }
  | { type: "transport.setBpm"; bpm: number };

export type CommandType = Command["type"];
export type CommandResult = { ok: true } | { ok: false; error: string };
