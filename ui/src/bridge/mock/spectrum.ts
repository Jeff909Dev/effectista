// The mock engine's spectrogram: a synthesized house loop's spectrum at the transport's position,
// its mid and its side, and what the current mode roughly does to them. It is a picture that moves with every knob and
// modifier, not a model of the DSP: the engine measures the real thing (contract.ts § The
// spectrogram). It keeps what a picture over time needs (the loop's recent frames, reverb tails,
// the punch's slow envelope, the echoes' sends), so tails ring, echoes repeat and a reversed run
// plays the frames before it backwards.

import {
  DELAY_DAMP_HZ,
  DELAY_FEEDBACK,
  DELAY_TIMES,
  FX_LFO_BEATS,
  LEVER_TYPES,
  PAD_IDS,
  SPECTRUM_BANDS,
  STEP_ECHO_TIME_BEATS,
  STEP_RATE_BEATS,
  STEP_REPEAT_SLICE_BEATS,
  type EngineState,
  type SpectrumFrame,
  type SpectrumSide,
  type StepFx,
  type StepFxKind,
} from "@shared/contract";
import { spectrumDb, spectrumEdges } from "@shared/spectrum";
import { patternBeats, stepAt } from "@shared/step-fx";
import { autoAmount, buildMacro } from "@shared/build";
import { filterCutoffHz } from "../../domain/single-fx";

const EDGES = spectrumEdges();
/** Each band's centre in Hz. */
const CENTRES = Array.from({ length: SPECTRUM_BANDS }, (_, k) => Math.sqrt(EDGES[k]! * EDGES[k + 1]!));
const BANDS_PER_OCTAVE = SPECTRUM_BANDS / Math.log2(EDGES[SPECTRUM_BANDS]! / EDGES[0]!);
/** Power of the analyser's floor in a band, -90 dB. */
const FLOOR = 1e-9;

type Bands = Float64Array;
const bands = () => new Float64Array(SPECTRUM_BANDS);
const bump = (hz: number, centre: number, octaves: number) => Math.exp(-0.5 * (Math.log2(hz / centre) / octaves) ** 2);
const wrap = (x: number, span: number) => ((x % span) + span) % span;
const clamp = (x: number, lo: number, hi: number) => Math.min(hi, Math.max(lo, x));
const fromDb = (d: number) => 10 ** (d / 10);
/** A deterministic wobble of +-1.5 dB per band and frame, so the loop is not a flat drawing. */
const jitter = (n: number, k: number) => {
  let h = (Math.imul(n, 374761393) + Math.imul(k, 668265263)) | 0;
  h = Math.imul(h ^ (h >>> 13), 1274126177);
  return fromDb(((((h ^ (h >>> 16)) >>> 0) / 4294967296) * 2 - 1) * 1.5);
};

const NOTES = { G1: 49, A1: 55, C2: 65.41, F3: 174.61, A3: 220, C4: 261.63, E4: 329.63, G4: 392 };
/** The bass's note on each beat of the bar, on the off-8th. */
const BASS = [NOTES.A1, NOTES.A1, NOTES.C2, NOTES.G1];
/** The pad's chord, a bar each: Am7, then Fmaj7. */
const CHORDS = [
  [NOTES.A3, NOTES.C4, NOTES.E4, NOTES.G4],
  [NOTES.F3, NOTES.A3, NOTES.C4, NOTES.E4],
];
/** The 16ths' hat accents: the off-8th opens. */
const HAT_ACCENT = [0.35, 0.6, 1, 0.6];

/** How much of each part plays in the side, as a share of its power in the mid: the hats and the pad are wide, the clap a little, the kick and the bass mono. */
const WIDE = { clap: 0.08, hat: 0.25, pad: 0.15 } as const;

/**
 * The loop's power in each band at `ppq`, in its mid and in its side: a kick on every beat with its
 * pitch drop and click, a clap on 2 and 4, 16th hats opening on the off-8ths, an off-beat bass with
 * its harmonics, and a pad that swells over the bar and ducks under the kick.
 */
export function loopPower(ppq: number): { mid: Bands; side: Bands } {
  const out = bands();
  const wide = bands();
  const beat = wrap(ppq, 1);
  const beatInBar = Math.floor(wrap(ppq, 4));
  const kick = Math.exp(-beat * 9);
  const kickHz = 48 + 90 * Math.exp(-beat * 40);
  const clap = beatInBar % 2 === 1 ? Math.exp(-beat * 7) : 0;
  const sixteenth = wrap(ppq * 4, 1);
  const accent = HAT_ACCENT[Math.floor(wrap(ppq * 4, 4))]!;
  const hat = accent * Math.exp(-sixteenth * (accent === 1 ? 6 : 16));
  const bassOn = beat >= 0.5 && beat < 0.95 ? 1 - (beat - 0.5) / 0.6 : 0;
  const bassHz = BASS[beatInBar]!;
  const chord = CHORDS[Math.floor(wrap(ppq / 4, CHORDS.length))]!;
  const swell = (0.55 + 0.45 * Math.sin((wrap(ppq, 4) / 4) * 2 * Math.PI - Math.PI / 2)) * (1 - 0.7 * kick);
  for (let k = 0; k < SPECTRUM_BANDS; k++) {
    const hz = CENTRES[k]!;
    let p = 0.05 * kick * kick * (bump(hz, kickHz, 0.22) + 0.25 * bump(hz, 2 * kickHz, 0.25)) + 0.0006 * Math.exp(-beat * 80) * bump(hz, 3500, 1.2);
    const clapP = 0.004 * clap * clap * (bump(hz, 1200, 1.3) + 0.4 * bump(hz, 5200, 0.8));
    const hatP = 0.0012 * hat * hat * (bump(hz, 8500, 0.55) + 0.7 * bump(hz, 13000, 0.4));
    for (let h = 1; h <= 5; h++) p += (0.012 * bassOn) / (h * h) * bump(hz, bassHz * h, 0.07);
    let padP = 0;
    for (const note of chord) for (let h = 1; h <= 3; h++) padP += ((0.0002 * swell) / (h * h)) * bump(hz, note * h, 0.05);
    out[k] = p + clapP + hatP + padP + 2e-9;
    wide[k] = WIDE.clap * clapP + WIDE.hat * hatP + WIDE.pad * padP;
  }
  return { mid: out, side: wide };
}

/** `p` moved by `shift` bands (positive is up), read between bands; what comes from outside is the floor. */
function shifted(p: Bands, shift: number): Bands {
  const out = bands();
  for (let k = 0; k < SPECTRUM_BANDS; k++) {
    const u = k - shift;
    const i = Math.floor(u);
    const t = u - i;
    const a = p[i] ?? FLOOR;
    const b = p[i + 1] ?? FLOOR;
    out[k] = a + (b - a) * t;
  }
  return out;
}

const blend = (dry: Bands, wet: Bands, mix: number) => dry.map((d, k) => d * (1 - mix) + wet[k]! * mix);
const total = (p: Bands) => p.reduce((a, x) => a + x, 0);

/** A low- or high-pass at `hz`: 12 dB an octave past it, and a bump of `resoDb` on it. */
function filtered(p: Bands, hz: number, high: boolean, resoDb: number): Bands {
  return p.map((x, k) => {
    const octaves = Math.log2(CENTRES[k]! / hz);
    const past = high ? -octaves : octaves;
    return x * fromDb(-(past > 0 ? 12 * past : 0) + resoDb * bump(CENTRES[k]!, hz, 0.2));
  });
}

/**
 * the crush at `amount`, its halves weighed by `rate` (contract.ts § SINGLE, crush): the
 * sample-and-hold folds what is over its new Nyquist back down (aliasing), the bits lay a noise
 * carpet under the sound while it plays.
 */
function crushed(p: Bands, amount: number, rate: number): Bands {
  const c = 1 - (1 - amount) ** 4;
  const hold = 1 + 7 * c * Math.min(1, 2 * rate);
  const bits = 16 - 12 * c * Math.min(1, 2 * (1 - rate));
  const nyquist = 24000 / hold;
  const noise = fromDb(-6.02 * bits - 8) * Math.min(1, total(p) * 40);
  const out = p.map((x) => x + noise);
  if (hold <= 1.01) return out;
  for (let k = 0; k < SPECTRUM_BANDS; k++) {
    // The hold's new rate mirrors each band about its Nyquist: band k sounds again at |2 nyquist - f|.
    const image = Math.abs(2 * nyquist - CENTRES[k]!);
    const u = Math.round(Math.log2(image / CENTRES[0]!) * BANDS_PER_OCTAVE);
    if (image > CENTRES[0]! && u < SPECTRUM_BANDS) out[u]! += 0.6 * p[k]!;
  }
  return out;
}

/** A mid and its side, as power per band. */
type Stereo = { mid: Bands; side: Bands };

/** DELAY's line: what each frame sent, by the seconds the analyser had run. */
type EchoLine = (Stereo & { t: number })[];
type SingleMemory = { slow: Bands; tail: Bands; clock: number; echo: EchoLine };
/** How far back DELAY's line reaches, and how many of its repeats the picture draws. */
const ECHO_SECONDS = 12;
const ECHO_REPEATS = 16;
/** The one-pole on what DELAY feeds back, as power per band: each repeat passes it once more. */
const ECHO_DAMP = CENTRES.map((hz) => 1 / (1 + (hz / DELAY_DAMP_HZ) ** 2));

/** The frame of the line at or just before `t`; null before it starts. */
function sentAt(line: EchoLine, t: number): Stereo | null {
  for (let i = line.length - 1; i >= 0; i--) if (line[i]!.t <= t + 1e-9) return line[i]!;
  return null;
}

/**
 * SINGLE's chain, in chain order, with each kind's two modifiers. The side keeps its share of the
 * mid through each kind until PAN, which scales it by WIDTH and pans both; DELAY repeats both;
 * VERB's tail is wide.
 */
function single(loop: Stereo, state: EngineState, ppq: number, dt: number, mem: SingleMemory): Stereo {
  const { pitch, drive, crush, filter, punch, pan, delay, verb } = state.single;
  const p = loop.mid;
  const share = p.map((x, k) => loop.side[k]! / x);
  let out = p;
  if (pitch.on && (pitch.amount !== 0 || pitch.a !== 0)) out = blend(out, shifted(out, ((pitch.amount + pitch.a / 100) / 12) * BANDS_PER_OCTAVE), pitch.b);
  if (drive.on && drive.amount > 0) {
    const g = 1 - (1 - drive.amount) ** 4;
    const h2 = shifted(out, BANDS_PER_OCTAVE);
    const h3 = shifted(out, Math.log2(3) * BANDS_PER_OCTAVE);
    const h5 = shifted(out, Math.log2(5) * BANDS_PER_OCTAVE);
    const sat = out.map((x, k) => {
      const tilt = fromDb(6 * drive.a * clamp(Math.log2(CENTRES[k]! / 1000) / 4, -1, 1));
      return (x * (1 - 0.3 * g) + g * (0.25 * h2[k]! + 0.6 * h3[k]! + 0.3 * h5[k]!)) * tilt;
    });
    out = blend(out, blend(out, sat, g), drive.b);
  }
  if (crush.on && crush.amount > 0) out = blend(out, crushed(out, crush.amount, crush.a), crush.b);
  if (filter.on && filter.amount !== 0) {
    const motion = 2 * filter.b * Math.sin((wrap(ppq, FX_LFO_BEATS) / FX_LFO_BEATS) * 2 * Math.PI);
    const hz = filterCutoffHz(filter.amount)! * 2 ** motion;
    out = filtered(out, hz, filter.amount > 0, 20 * Math.log10(16 ** filter.a));
  }
  // PUNCH: the attack (now over the slow envelope) gains with the amount, the tail with SUSTAIN.
  const tau = 0.12 * 4 ** (1 - 2 * punch.a);
  const follow = 1 - Math.exp(-dt / tau);
  const was = out;
  if (punch.on && (punch.amount !== 0 || punch.b !== 0)) {
    out = out.map((x, k) => {
      const ratioDb = 10 * Math.log10((x + 1e-12) / (mem.slow[k]! + 1e-12));
      const attack = punch.amount * 12 * clamp(ratioDb / 6, 0, 1);
      const tail = clamp(punch.b * clamp(-ratioDb, 0, 24), -12, 12);
      return x * fromDb(attack + tail);
    });
  }
  for (let k = 0; k < SPECTRUM_BANDS; k++) mem.slow[k]! += (was[k]! - mem.slow[k]!) * follow;
  let side = out.map((x, k) => x * share[k]!);
  if (pan.on) {
    // WIDTH scales the side, then the balance law at the knob plus AUTO's sine: the mid dips, and
    // what one side loses of the other moves into the side.
    const at = clamp(pan.amount + pan.b * Math.sin((wrap(ppq, FX_LFO_BEATS) / FX_LFO_BEATS) * 2 * Math.PI), -1, 1);
    const gl = at > 0 ? Math.cos((at * Math.PI) / 2) : 1;
    const gr = at < 0 ? Math.cos((-at * Math.PI) / 2) : 1;
    const a2 = ((gl + gr) / 2) ** 2;
    const b2 = ((gl - gr) / 2) ** 2;
    const s = side.map((x) => x * pan.a * pan.a);
    side = out.map((m, k) => b2 * m + a2 * s[k]!);
    out = out.map((m, k) => a2 * m + b2 * s[k]!);
  }
  // DELAY: what it sends comes back TIME later at the tempo, each repeat DELAY_FEEDBACK * FEEDBACK
  // lower and darker above DELAY_DAMP_HZ. It rings on after the knob drops; off, its line empties.
  mem.clock += dt;
  if (!delay.on) mem.echo.length = 0;
  else {
    const send = delay.amount * delay.amount;
    mem.echo.push({ t: mem.clock, mid: out.map((x) => x * send), side: side.map((x) => x * send) });
    while (mem.echo.length > 1 && mem.echo[0]!.t < mem.clock - ECHO_SECONDS) mem.echo.shift();
    const time = (DELAY_TIMES[Math.round(delay.a)]!.beats * 60) / state.transport.bpm;
    const echoes: Stereo = { mid: bands(), side: bands() };
    for (let r = 1; r <= ECHO_REPEATS && r * time <= ECHO_SECONDS; r++) {
      const back = sentAt(mem.echo, mem.clock - r * time);
      if (!back) break;
      const g = (DELAY_FEEDBACK * delay.b) ** (2 * r - 2);
      for (let k = 0; k < SPECTRUM_BANDS; k++) {
        const gk = g * ECHO_DAMP[k]! ** (r - 1);
        echoes.mid[k]! += back.mid[k]! * gk;
        echoes.side[k]! += back.side[k]! * gk;
      }
    }
    out = out.map((x, k) => x + echoes.mid[k]!);
    side = side.map((x, k) => x + echoes.side[k]!);
  }
  // VERB: a tail per band that SIZE makes longer and DAMP darker; it rings even after the knob drops.
  const rt60 = 0.3 + 4.2 * verb.a * verb.a;
  for (let k = 0; k < SPECTRUM_BANDS; k++) {
    const damp = 1 - 0.85 * verb.b * clamp(Math.log2(CENTRES[k]! / 1500) / 3, 0, 1);
    const keep = 10 ** ((-6 * dt) / (rt60 * damp));
    mem.tail[k] = mem.tail[k]! * keep + out[k]! * (1 - keep) * (verb.on ? 1 : 0);
  }
  if (verb.on && verb.amount > 0) {
    const ring = mem.tail.map((t, k) => verb.amount * 2.5 * (0.6 * t + 0.2 * (mem.tail[k - 1] ?? 0) + 0.2 * (mem.tail[k + 1] ?? 0)));
    out = out.map((x, k) => x + ring[k]!);
    side = side.map((x, k) => x + 0.8 * ring[k]!);
  }
  return { mid: out, side };
}

/** The run of `row`'s painted steps that holds step `s`, inside one repeat of the pattern. */
function runOf(steps: readonly number[], s: number): { start: number; length: number } | null {
  if (!steps.includes(s)) return null;
  let start = s;
  while (start > 0 && steps.includes(start - 1)) start--;
  let end = s;
  while (steps.includes(end + 1)) end++;
  return { start, length: end - start + 1 };
}

type History = { ppq: number; p: Bands }[];
/** How far back the history keeps the loop: the longest run, 16 beats, and an echo's repeats. */
const HISTORY_BEATS = 24;

/** The loop's frame at or just before `ppq`: what the capture holds there. Silence before it starts. */
function heard(history: History, ppq: number): Bands {
  for (let i = history.length - 1; i >= 0; i--) if (history[i]!.ppq <= ppq + 1e-9) return history[i]!.p;
  return bands().fill(FLOOR);
}

type StepMemory = { echo: History; tail: Bands };

/** STEP's grid at `ppq`, roughly: where the rows on the step under the transport read, and what they do to it. */
function step(loop: Stereo, state: EngineState, ppq: number, playing: boolean, dt: number, history: History, mem: StepMemory): Stereo {
  const p = loop.mid;
  const fx: StepFx = state.step;
  const rate = STEP_RATE_BEATS[fx.rate];
  const s = stepAt(fx, ppq);
  const on = (k: StepFxKind) => playing && fx.rows[k].on && fx.rows[k].steps.includes(s);
  let out = p;
  const position = (["tape", "reverse", "repeat"] as const).find(on);
  if (position) {
    const run = runOf(fx.rows[position].steps, s)!;
    const start = Math.floor(ppq / patternBeats(fx)) * patternBeats(fx) + run.start * rate;
    const i = ppq - start;
    const n = run.length * rate;
    if (position === "repeat") out = heard(history, start + wrap(i, STEP_REPEAT_SLICE_BEATS[fx.rows.repeat.option]!));
    else if (position === "reverse") out = heard(history, start - i - 0.02);
    else {
      const stop = fx.rows.tape.option === 0;
      const speed = stop ? 1 - i / n : i / n;
      const read = heard(history, start + (stop ? i - (i * i) / (2 * n) : (i * i) / (2 * n)));
      out = shifted(read, Math.log2(Math.max(0.05, speed)) * BANDS_PER_OCTAVE).map((x) => x * clamp(speed * 1.5, 0.02, 1));
    }
  }
  const sent = out;
  if (on("filter")) {
    const { amount, option } = fx.rows.filter;
    out = filtered(out, option === 1 ? 20 * 250 ** amount : 20000 * 0.01 ** amount, option === 1, 6);
  }
  if (on("crush")) out = crushed(out, fx.rows.crush.amount, 0.5);
  // ECHO and VERB take what plays on the run, before the gate, and ring on after it.
  const echoSend = on("echo") ? sent : bands();
  mem.echo.push({ ppq, p: echoSend });
  while (mem.echo.length > 1 && mem.echo[0]!.ppq < ppq - HISTORY_BEATS) mem.echo.shift();
  const time = STEP_ECHO_TIME_BEATS[fx.rows.echo.option]!;
  const feedback = 0.75 * fx.rows.echo.amount;
  const echoes = bands();
  for (let r = 1; r <= 8; r++) {
    const back = heard(mem.echo, ppq - r * time);
    const g = feedback ** (2 * r - 2) * 0.5;
    for (let k = 0; k < SPECTRUM_BANDS; k++) echoes[k]! += back[k]! * g * (CENTRES[k]! > 4000 ? 0.5 ** r : 1);
  }
  const keep = 10 ** ((-6 * dt) / 2.4);
  for (let k = 0; k < SPECTRUM_BANDS; k++) mem.tail[k] = mem.tail[k]! * keep + (on("verb") ? sent[k]! * fx.rows.verb.amount * (1 - keep) : 0);
  if (on("gate")) out = out.map((x) => x * (1 - fx.rows.gate.amount) ** 2);
  // The side keeps the loop's share through the rows and the echoes; the verb's tail is wide.
  const share = p.map((x, k) => loop.side[k]! / x);
  return {
    mid: out.map((x, k) => x + echoes[k]! + 2.5 * mem.tail[k]!),
    side: out.map((x, k) => (x + echoes[k]!) * share[k]! + 2.5 * 0.8 * mem.tail[k]!),
  };
}

/** Short visual bursts, independent of the transport. Observe commands as well as frames
 * so a pad pressed and released between two ticks still makes a mark on the picture. */
function createPadVoices() {
  const age = PAD_IDS.map(() => Infinity);
  let hitAge = Infinity;
  let previous: EngineState["build"] | undefined;

  function observe({ build, mode, global }: EngineState) {
    const active = mode === "build" && !global.bypass;
    if (!active) hitAge = Infinity;
    if (!active || previous?.bankIndex !== build.bankIndex) age.fill(Infinity);
    if (active) {
      build.pads.forEach((down, i) => {
        if (down && !previous?.pads[i]) age[i] = 0;
      });
    }
    previous = build;
  }

  function mix(wet: Stereo, { build }: EngineState, dt: number) {
    const bank = build.banks[build.bankIndex]!;
    for (const [i, elapsed] of age.entries()) {
      const pad = bank.pads[i]!;
      if (!pad.loaded || elapsed >= (pad.seconds || 0.5)) continue;
      const power = 0.008 * fromDb(build.volume) * Math.exp(-14 * elapsed);
      const centre = 900 * 2 ** i;
      for (let k = 0; k < SPECTRUM_BANDS; k++) wet.mid[k]! += power * bump(CENTRES[k]!, centre, 1);
      age[i] = elapsed + dt;
    }
    const hit = build.hitSound;
    if (hit.loaded && hitAge < 0.5) {
      const power = 0.008 * fromDb(build.volume) * Math.exp(-14 * hitAge);
      for (let k = 0; k < SPECTRUM_BANDS; k++) wet.mid[k]! += power * bump(CENTRES[k]!, 900 * 2 ** hit.pad, 1);
      hitAge += dt;
    }
    return wet;
  }
  return { observe, mix, land: () => { hitAge = 0; } };
}

type BuildMemory = { spiral: History; start: number | null; tail: Bands };

function buildSpectrum(loop: Stereo, { build, transport }: EngineState, ppq: number, dt: number, mem: BuildMemory, frame: number, playing: boolean, release: number): Stereo {
  const m = buildMacro(build.dropped ? 0 : Math.max(build.amount, autoAmount(build.auto, ppq), release));
  const rollHz = 900 * 2 ** (build.rollSound.pad + m.pitch / 12);
  const age = m.rate ? wrap(ppq * m.rate, 1) * 60 / (m.rate * transport.bpm) : Infinity;
  const roll = playing && build.rollSound.loaded ? 0.008 * fromDb(build.volume + m.rollDb) * Math.exp(-40 * age) : 0;
  let spiral = false;
  let gating = false;
  if (build.dropped) {
    mem.spiral.length = 0;
    mem.tail.fill(0);
  } else {
    for (const lever of build.levers) {
      if (!lever.on) continue;
      switch (LEVER_TYPES[lever.type]) {
        case "NOISE UP": m.noise = 1; break;
        case "FILTER UP": m.filter = 1; break;
        case "SPIRAL UP": spiral = true; break;
        case "REVERB UP": m.verb = 0.6; break;
        case "ROLL UP": gating = true; break;
        case "PITCH UP": m.pitch = 12; break;
      }
    }
  }
  const gate = gating && wrap(ppq * 4, 1) >= 0.5 ? 0 : 1;
  const process = (p: Bands, addRoll = false) => {
    let pitched = m.pitch ? shifted(p, (m.pitch / 12) * BANDS_PER_OCTAVE) : p;
    if (addRoll && roll) pitched = pitched.map((x, k) => x + roll * bump(CENTRES[k]!, rollHz, 1));
    const hp = m.filter ? filtered(pitched, 20 * 100 ** m.filter, true, 0) : pitched;
    return hp.map((x) => x * gate ** 2);
  };
  const mid = process(loop.mid, true);
  const side = process(loop.side);
  // One noise source shared by L and R. Spread its power across the passband.
  if (m.noise) {
    const centre = 400 * 20 ** m.noise;
    const shape = CENTRES.map((hz) => bump(hz, centre, 0.85));
    const scale = (0.25 * m.noise ** 2) ** 2 / shape.reduce((a, x) => a + x, 0);
    for (let k = 0; k < SPECTRUM_BANDS; k++) mid[k]! += scale * shape[k]! * jitter(frame, k);
  }
  const keep = 10 ** (-6 * dt / 3);
  for (let k = 0; k < SPECTRUM_BANDS; k++) {
    mem.tail[k] = keep * mem.tail[k]! + (1 - keep) * mid[k]! * m.verb;
    mid[k]! += mem.tail[k]!;
    side[k]! += 0.8 * mem.tail[k]!;
  }
  // The spiral's tap halves each beat. Do not accumulate history on a stopped clock.
  if (!spiral || ppq <= (mem.spiral.at(-1)?.ppq ?? -Infinity)) {
    mem.spiral.length = 0;
    mem.start = null;
  }
  if (spiral) {
    mem.start ??= ppq;
    const tap = 0.25 / 2 ** Math.min(3, Math.floor(ppq - mem.start));
    const echo = heard(mem.spiral, ppq - tap);
    for (let k = 0; k < SPECTRUM_BANDS; k++) {
      const back = 0.8 ** 2 * echo[k]! * ECHO_DAMP[k]!;
      mid[k]! += back;
      side[k]! += back * 0.5;
    }
    mem.spiral.push({ ppq, p: mid.slice() });
    while (mem.spiral[0]!.ppq < ppq - 0.5) mem.spiral.shift();
  }
  return { mid, side };
}

const levels = (p: Bands) => Array.from(p, (x) => spectrumDb(Math.max(x, FLOOR)));

/** The mid's and the side's bands as levels, and a waveform column whose RMS follows the power and whose peaks sit 8 dB or so over it, as a track's do. */
function sideOf({ mid, side }: Stereo, attack: number): SpectrumSide {
  const rms = Math.min(1, Math.sqrt(total(mid) + total(side)) * 0.55);
  const peak = Math.min(1, rms * (2.2 + 1.6 * attack));
  return { bands: levels(mid), side: levels(side), min: -peak * 0.94, max: peak, rms };
}

export type MockAnalyser = {
  observe(state: EngineState): void;
  land(): void;
  /** The frame at `ppq`, `dt` seconds after the last one. */
  frame(state: EngineState, ppq: number, playing: boolean, dt: number, release?: number): SpectrumFrame;
};

export function createMockAnalyser(): MockAnalyser {
  const history: History = [];
  const singleMemory: SingleMemory = { slow: bands(), tail: bands(), clock: 0, echo: [] };
  const stepMemory: StepMemory = { echo: [], tail: bands() };
  const pads = createPadVoices();
  const buildMemory: BuildMemory = { spiral: [], start: null, tail: bands() };
  let n = 0;
  return {
    observe: pads.observe,
    land() {
      pads.land();
      buildMemory.spiral.length = 0;
      buildMemory.start = null;
      buildMemory.tail.fill(0);
    },
    frame(state, ppq, playing, dt, release = 0) {
      pads.observe(state);
      if (state.global.bypass || state.mode !== "build") {
        buildMemory.spiral.length = 0;
        buildMemory.start = null;
        buildMemory.tail.fill(0);
      }
      n++;
      // The Standalone's input is DEMO, which plays only while its clock plays.
      const silent = state.standalone && !playing;
      const source = silent ? null : loopPower(ppq);
      const loop: Stereo = source
        ? { mid: source.mid.map((x, k) => x * jitter(n, k)), side: source.side.map((x, k) => x * jitter(n, k)) }
        : { mid: bands().fill(FLOOR), side: bands() };
      history.push({ ppq, p: loop.mid });
      while (history.length > 1 && history[0]!.ppq < ppq - HISTORY_BEATS) history.shift();
      if (!playing) history.length = 0;
      // A chain that stops running starts again from silence: DELAY's line empties.
      if (state.global.bypass || state.mode !== "single") singleMemory.echo.length = 0;
      const wet = state.global.bypass
        ? loop
        : state.mode === "single"
          ? single(loop, state, ppq, dt, singleMemory)
          : state.mode === "build"
            ? pads.mix(buildSpectrum(loop, state, ppq, dt, buildMemory, n, playing, release), state, dt)
            : step(loop, state, ppq, playing, dt, history, stepMemory);
      const gain = state.global.bypass ? 1 : fromDb(state.global.output);
      const mix = state.global.bypass ? 1 : state.global.mix;
      const out: Stereo = {
        mid: wet.mid.map((x, k) => (x * mix + loop.mid[k]! * (1 - mix)) * gain),
        side: wet.side.map((x, k) => (x * mix + loop.side[k]! * (1 - mix)) * gain),
      };
      const attack = Math.exp(-wrap(ppq, 1) * 9);
      return { input: sideOf(loop, silent ? 0 : attack), output: sideOf(out, silent ? 0 : attack), ppq };
    },
  };
}
