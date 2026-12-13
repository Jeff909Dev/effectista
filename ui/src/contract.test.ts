import {
  PARAMS,
  SINGLE_FX_KINDS,
  SINGLE_FX_SPECS,
  SINGLE_KINDS_AFTER_STEP,
  SINGLE_SLOTS,
  STEP_AMOUNT_KINDS,
  STEP_FX_KINDS,
  STEP_FX_SPECS,
  STEP_OPTION_KINDS,
} from "@shared/contract";
import { DEFAULT_PRESET } from "@shared/contract";
import { PRESETS, resolvePreset } from "@shared/presets";
import { describe, expect, it } from "vitest";
import { freshState, paramsOf } from "./bridge/mock";
import { placeOf } from "./domain/params";

/** The host's parameter order as 1.0 shipped it: a saved set and its automation find each by its index. */
const FIRST_RELEASE_ORDER = [
  "mode", "mix", "output", "bypass",
  "pitch.on", "pitch.amount", "pitch.a", "pitch.b", "drive.on", "drive.amount", "drive.a", "drive.b",
  "crush.on", "crush.amount", "crush.a", "crush.b", "filter.on", "filter.amount", "filter.a", "filter.b",
  "punch.on", "punch.amount", "punch.a", "punch.b", "pan.on", "pan.amount", "pan.a", "pan.b",
  "verb.on", "verb.amount", "verb.a", "verb.b",
  "step.repeat.on", "step.repeat.option", "step.reverse.on", "step.tape.on", "step.tape.option", "step.gate.on", "step.gate.amount",
  "step.filter.on", "step.filter.amount", "step.filter.option", "step.crush.on", "step.crush.amount",
  "step.echo.on", "step.echo.amount", "step.echo.option", "step.verb.on", "step.verb.amount",
];

describe("contract", () => {
  it("keeps every parameter of the first release at its index, and appends the kinds added since after STEP", () => {
    const ids = PARAMS.map((p) => p.id);
    expect(ids.slice(0, FIRST_RELEASE_ORDER.length)).toEqual(FIRST_RELEASE_ORDER);
    expect(ids.slice(FIRST_RELEASE_ORDER.length, 53)).toEqual(SINGLE_KINDS_AFTER_STEP.flatMap((k) => SINGLE_SLOTS.map((slot) => `${k}.${slot}`)));
    expect(SINGLE_KINDS_AFTER_STEP).toEqual(["delay"]);
  });

  it("keeps the first 53 AU hints at 1 and gives every appended parameter a newer hint", () => {
    expect(PARAMS).toHaveLength(77);
    PARAMS.forEach((p, i) => {
      const version = p.version;
      expect(version).toBe(i < 53 ? 1 : i < 72 ? 2 : 3);
    });
  });

  it("lists exactly the STEP rows with an amount and with an option", () => {
    expect([...STEP_AMOUNT_KINDS]).toEqual(STEP_FX_KINDS.filter((k) => STEP_FX_SPECS[k].amount !== null));
    expect([...STEP_OPTION_KINDS]).toEqual(STEP_FX_KINDS.filter((k) => STEP_FX_SPECS[k].options.length > 0));
  });

  it("places every parameter in EngineState, and a fresh state holds each at its default", () => {
    for (const p of PARAMS) expect(placeOf(p.id), p.id).not.toBeNull();
    expect(paramsOf(freshState())).toEqual(Object.fromEntries(PARAMS.map((p) => [p.id, p.default])));
  });

  it("starts on INIT: every kind on at its spec's defaults, the first preset", () => {
    expect(PRESETS[0]?.name).toBe(DEFAULT_PRESET);
    const chain = resolvePreset(DEFAULT_PRESET);
    for (const k of SINGLE_FX_KINDS) {
      const spec = SINGLE_FX_SPECS[k];
      expect(chain?.[k]).toEqual({ on: true, amount: spec.amount.default, a: spec.a.default, b: spec.b.default });
    }
    expect(freshState().single).toEqual(chain);
    expect(freshState().preset).toEqual({ name: DEFAULT_PRESET, modified: false });
  });

  it("gives every preset a unique name, a description and only known kinds and slots, inside their ranges", () => {
    expect(new Set(PRESETS.map((p) => p.name)).size).toBe(PRESETS.length);
    expect(PRESETS.length).toBeGreaterThanOrEqual(4);
    for (const p of PRESETS) {
      expect(p.description.length, p.name).toBeGreaterThan(20);
      for (const [kind, slot] of Object.entries(p.single)) {
        const spec = SINGLE_FX_SPECS[kind as keyof typeof SINGLE_FX_SPECS];
        expect(spec, `${p.name} ${kind}`).toBeDefined();
        for (const [key, value] of Object.entries(slot)) {
          if (key === "on") continue;
          const knob = spec[key as "amount" | "a" | "b"];
          expect(knob, `${p.name} ${kind}.${key}`).toBeDefined();
          expect(value as number).toBeGreaterThanOrEqual(knob.min);
          expect(value as number).toBeLessThanOrEqual(knob.max);
        }
      }
    }
  });
});
