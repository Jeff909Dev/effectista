import type { Bank, BuildState } from "@shared/contract";

type Timing = number | { bpm: number };

function bank(name: string, kind: Bank["kind"], names: string[], timing: Timing[], source: Bank["source"] = "user"): Bank {
  return {
    name, kind, source,
    pads: names.map((pad, i) => {
      const t = timing[i]!;
      return { name: pad, seconds: typeof t === "number" ? t : 0, bpm: typeof t === "number" ? null : t.bpm, loaded: true };
    }),
  };
}

export const factoryBanks = () => [
  bank("909 FACTORY", "classic", ["CLAP", "SNARE", "OPEN HAT", "CRASH"], [0.48, 0.4, 0.5, 2], "factory"),
  bank("BUILD FACTORY", "basic", ["NOISE RISER", "SWEEP DOWN", "SUB BOOM", "REVERSE CRASH"], [4, 2, 1.5, 2], "factory"),
];

/** Shared by the mock and the JUCE stand-in in the browser checks. */
export function freshBuild(banks = factoryBanks()): BuildState {
  const sound = (pad: number) => ({ bank: 0, pad, name: banks[0]!.pads[pad]!.name, loaded: banks[0]!.pads[pad]!.loaded });
  return {
    auto: { running: false, startPpq: 0, bars: 8 },
    autoPressed: false, rollSound: sound(0), hitSound: sound(3),
    on: false, amount: 0, length: 1, drop: false, dropped: false,
    levers: [0, 1, 2].map((type) => ({ on: false, type })),
    bank: 0, bankIndex: 0, pads: [false, false, false, false], banks,
    roll: 0, color: 0, colorType: 0, volume: 0,
  };
}

/** Display metadata from the design, without audio or file paths.
 * SNARE ROLLS is given in bars, converted here at the starting tempo. */
export function demoBanks(bpm: number) {
  const bar = 4 * 60 / bpm;
  return [
    bank("909 DRUMS", "classic", ["909 CLAP", "909 OPEN HAT", "909 RIDE", "909 CRASH"], [0.48, 0.47, 1.92, 4.07]),
    bank("909 EXTRA", "classic", ["909 KICK", "909 CLOSED HAT", "909 CRASH 2", "909 REVERSE"], [0.48, 0.07, 2.13, 2.20]),
    bank("808 & CHICAGO", "classic", ["808 CLAP", "808 CYMBAL", "CLASSIC SNARE", "DISCO SNARE"], [0.48, 3.37, 0.22, 1.00]),
    bank("SNARE ROLLS", "basic", ["SNARE ROLL 1", "SNARE ROLL 2", "SNARE ROLL 3", "SNARE ROLL 4"], [8 * bar, 4 * bar, 4 * bar, 4 * bar]),
    bank("RISERS", "basic", ["RISER 1", "RISER 2", "RISER 3", "ANALOG RISER"], [7.6, 19.2, 3.8, 19.2]),
    bank("NOISE", "basic", ["WHITE NOISE", "SWEEP", "TRANSITION", "CYMBAL RISER"], [14.8, 15.2, 28.1, 8.0]),
    bank("IMPACTS", "basic", ["IMPACT 1", "IMPACT 2", "SUB BOOM", "IMPACT 3"], [8.1, 7.6, 11.4, 3.7]),
    bank("REVERSE & DOWN", "basic", ["REV CRASH 1", "REV CRASH 2", "DOWNLIFTER", "DOWN SWEEP"], [1.9, 1.5, 15.2, 12.7]),
    bank("VOCAL SHOUTS", "basic", ["HANDS UP", "COME ON", "YEAH", "HEY"], [3.2, 2.2, 0.7, 3.8]),
    bank("BIG BUILDS", "complex", ["BIG BUILD", "DRUM BUILDUP", "SNARE BUILD", "WAR CHANT"], [{ bpm: 132 }, { bpm: 125 }, { bpm: 126 }, 4.0]),
    bank("SYNTH RISERS", "complex", ["GRAVITY RISER", "PHASE RISER", "48-BAR UPLIFT", "RISER LOOP"], [{ bpm: 134 }, { bpm: 128 }, { bpm: 126 }, { bpm: 125 }]),
  ];
}
