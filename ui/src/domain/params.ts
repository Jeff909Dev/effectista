// A host parameter's place in EngineState (shared/contract.ts § Host parameters): the value the
// UI draws for an id, and the state with one parameter changed, which the mock engine applies.

import {
  MODES,
  PAD_IDS,
  PARAM_BY_ID,
  type BuildState,
  SINGLE_FX_KINDS,
  STEP_FX_KINDS,
  type EngineState,
  type ParamId,
  type SingleFxKind,
  type SingleSlot,
  type StepFxKind,
} from "@shared/contract";

type Place =
  | { at: "mode" }
  | { at: "build"; key: keyof Pick<BuildState, "on" | "amount" | "length" | "drop" | "autoPressed" | "bank" | "roll" | "color" | "colorType" | "volume"> }
  | { at: "sound"; key: "rollSound" | "hitSound"; field: "bank" | "pad" }
  | { at: "lever"; index: number; field: "on" | "type" }
  | { at: "pad"; index: number }
  | { at: "global"; key: "mix" | "output" | "bypass" }
  | { at: "single"; kind: SingleFxKind; slot: SingleSlot }
  | { at: "step"; kind: StepFxKind; field: "on" | "amount" | "option" };

/** Where an id lives in EngineState; null for an id that is not a parameter. */
export function placeOf(id: string): Place | null {
  if (id === "mode") return { at: "mode" };
  if (id === "mix" || id === "output" || id === "bypass") return { at: "global", key: id };
  const parts = id.split(".");
  if ((parts[0] === "build" || parts[0] === "sampler") && PARAM_BY_ID.has(id)) {
    if (id === "build.auto") return { at: "build", key: "autoPressed" };
    if (parts[0] === "build" && (parts[1] === "roll" || parts[1] === "hit"))
      return { at: "sound", key: `${parts[1]}Sound`, field: parts[2] as "bank" | "pad" };
    if (parts[1] === "pad") return { at: "pad", index: PAD_IDS.findIndex((k) => k === parts[2]) };
    if (parts.length === 3) return { at: "lever", index: Number(parts[1]?.at(-1)) - 1, field: parts[2] as "on" | "type" };
    return { at: "build", key: parts[1] } as Place;
  }
  if (parts.length === 2) {
    const [kind, slot] = parts as [string, string];
    if ((SINGLE_FX_KINDS as readonly string[]).includes(kind) && ["on", "amount", "a", "b"].includes(slot))
      return { at: "single", kind: kind as SingleFxKind, slot: slot as SingleSlot };
  }
  if (parts.length === 3 && parts[0] === "step") {
    const [, kind, field] = parts as [string, string, string];
    if ((STEP_FX_KINDS as readonly string[]).includes(kind) && ["on", "amount", "option"].includes(field))
      return { at: "step", kind: kind as StepFxKind, field: field as "on" | "amount" | "option" };
  }
  return null;
}

/** A parameter's value as it crosses the bridge: a bool 0 or 1, a choice its index. */
export function paramOf(state: EngineState, id: ParamId): number {
  const place = placeOf(id);
  if (!place) throw new Error(`Not a parameter: ${id}`);
  switch (place.at) {
    case "mode":
      return MODES.indexOf(state.baseMode);
    case "build":
      return Number(state.build[place.key]);
    case "sound":
      return state.build[place.key][place.field];
    case "lever":
      return Number(state.build.levers[place.index]?.[place.field]);
    case "pad":
      return Number(state.build.pads[place.index]);
    case "global":
      return place.key === "bypass" ? Number(state.global.bypass) : state.global[place.key];
    case "single": {
      const slot = state.single[place.kind];
      return place.slot === "on" ? Number(slot.on) : slot[place.slot];
    }
    case "step": {
      const row = state.step.rows[place.kind];
      return place.field === "on" ? Number(row.on) : row[place.field];
    }
  }
}

/** `state` with one parameter at `value`, a value paramValue already kept. */
export function withParam(state: EngineState, id: ParamId, value: number): EngineState {
  const place = placeOf(id);
  if (!place) throw new Error(`Not a parameter: ${id}`);
  switch (place.at) {
    case "mode": {
      const baseMode = MODES[value] ?? "single";
      return { ...state, baseMode, mode: state.build.on ? "build" : baseMode };
    }
    case "build": {
      const build = { ...state.build, [place.key]: typeof state.build[place.key] === "boolean" ? value >= 0.5 : value };
      build.bankIndex = Math.min(build.bank, Math.max(0, build.banks.length - 1));
      return { ...state, build, mode: build.on ? "build" : state.baseMode };
    }
    case "sound": {
      const sound = { ...state.build[place.key], [place.field]: value };
      const pad = state.build.banks[Math.min(sound.bank, state.build.banks.length - 1)]!.pads[sound.pad]!;
      return { ...state, build: { ...state.build, [place.key]: { ...sound, name: pad.name, loaded: pad.loaded } } };
    }
    case "lever": {
      const levers = state.build.levers.map((l, i) => i === place.index ? { ...l, [place.field]: place.field === "on" ? value >= 0.5 : value } : l);
      return { ...state, build: { ...state.build, levers } };
    }
    case "pad": {
      const pads = state.build.pads.map((p, i) => i === place.index ? value >= 0.5 : p);
      return { ...state, build: { ...state.build, pads } };
    }
    case "global":
      return { ...state, global: { ...state.global, [place.key]: place.key === "bypass" ? value >= 0.5 : value } };
    case "single": {
      const slot = state.single[place.kind];
      return { ...state, single: { ...state.single, [place.kind]: { ...slot, [place.slot]: place.slot === "on" ? value >= 0.5 : value } } };
    }
    case "step": {
      const row = state.step.rows[place.kind];
      const next = { ...row, [place.field]: place.field === "on" ? value >= 0.5 : value };
      return { ...state, step: { ...state.step, rows: { ...state.step.rows, [place.kind]: next } } };
    }
  }
}
