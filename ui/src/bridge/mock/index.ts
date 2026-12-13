// The in-browser engine: every message of shared/contract.ts, with the engine's rules from shared/
// (paramValue, normalizeStepFx, diceStepFx, the presets) and a synthesized spectrogram. The UI runs
// on it outside the plugin, in `npm run dev` and in `npm run shots`.

import { autoAmount } from "@shared/build";
import {
  BUILD_LENGTHS,
  DEFAULT_PRESET,
  GROUP_IDS,
  INTERNAL_BPM,
  MODES,
  PARAMS,
  SPECTRUM_FPS,
  keepParam,
  type Command,
  type CommandResult,
  type EngineState,
  type GroupId,
  type Mode,
  type ParamId,
  type SingleFx,
} from "@shared/contract";
import { resolvePreset, sameChain } from "@shared/presets";
import { defaultStepFx, diceStepFx, withGrid } from "@shared/step-fx";
import { paramOf, placeOf, withParam } from "../../domain/params";
import type { Engine, EngineEventMap, EngineEventName, Unsubscribe } from "../types";
import { demoBanks, freshBuild } from "./banks";
import { createMockAnalyser } from "./spectrum";

export type MockOptions = {
  mode: Mode | "build";
  demoBanks: boolean;
  autoBar: number | null;
  preset: string;
  /** The internal clock plays from the start. */
  play: boolean;
  bpm: number;
  bypass: boolean;
  /** A grid dealt at the start with this seed (drums, density 0.5); null: an empty grid. */
  dice: number | null;
  /** Parameters set after the preset, in order: what a shot starts from. */
  set: readonly { id: string; value: number }[];
  /** The 30 Hz ticks and frames run; off, only state changes go out (unit tests). */
  ticks: boolean;
};

export const DEFAULT_MOCK: MockOptions = { mode: "single", demoBanks: false, autoBar: null, preset: DEFAULT_PRESET, play: false, bpm: INTERNAL_BPM.default, bypass: false, dice: null, set: [], ticks: true };

/** "drive.amount:0.8,drive.a:-0.5": each pair a param.set; what does not parse is left out. */
function parseSet(text: string | null): MockOptions["set"] {
  if (!text) return [];
  return text.split(",").flatMap((pair) => {
    const [id, value] = pair.split(":");
    const n = Number(value);
    return id && value !== undefined && Number.isFinite(n) ? [{ id, value: n }] : [];
  });
}

/** ?mode=step&preset=LO-FI&play=1&bpm=128&bypass=1&dice=7&set=drive.amount:0.8,drive.a:-0.5 */
export function mockOptionsFromSearch(search: string): MockOptions {
  const q = new URLSearchParams(search);
  const auto = q.get("build") === "auto";
  const bar = Number(q.get("bar"));
  const mode = auto ? "build" : q.get("mode");
  const bpm = Number(q.get("bpm"));
  const dice = q.get("dice");
  return {
    ...DEFAULT_MOCK,
    autoBar: auto ? Math.max(1, Number.isInteger(bar) ? bar : 1) : null,
    demoBanks: q.get("banks") === "demo",
    mode: mode === "build" ? mode : (MODES as readonly string[]).includes(mode ?? "") ? (mode as Mode) : "single",
    preset: q.get("preset") ?? DEFAULT_PRESET,
    play: auto || q.get("play") === "1",
    bpm: Number.isFinite(bpm) && bpm >= INTERNAL_BPM.min && bpm <= INTERNAL_BPM.max ? bpm : INTERNAL_BPM.default,
    bypass: q.get("bypass") === "1",
    dice: dice !== null && /^\d+$/.test(dice) ? Number(dice) : null,
    set: parseSet(q.get("set")),
  };
}

/** A fresh instance: every parameter at its default, the default grid, INIT. */
export function freshState(): EngineState {
  let state: EngineState = {
    version: 1,
    mode: "single",
    baseMode: "single",
    build: freshBuild(),
    single: resolvePreset(DEFAULT_PRESET) as SingleFx,
    step: defaultStepFx(),
    global: { mix: 1, output: 0, bypass: false },
    preset: { name: DEFAULT_PRESET, modified: false },
    internalBpm: INTERNAL_BPM.default,
    transport: { source: "internal", bpm: INTERNAL_BPM.default, playing: false },
    standalone: true,
  };
  for (const spec of PARAMS) state = withParam(state, spec.id, spec.default);
  return state;
}

const withPresetState = (state: EngineState): EngineState => ({
  ...state,
  preset: { name: state.preset.name, modified: !sameChain(state.single, resolvePreset(state.preset.name)) },
});

const nextBar = (ppq: number) => (Math.floor(ppq / 4 + 1e-9) + 1) * 4;
const lengthBars = (state: EngineState) => Number(BUILD_LENGTHS[state.build.length]);

function landed(state: EngineState): EngineState {
  const b = state.build;
  const dropped = !b.auto.running && b.amount >= 0.05;
  return { ...state, build: { ...b, dropped, auto: { ...b.auto, running: false } } };
}

/** What the engine does with a command, as a pure step: the next state, or why it was rejected. */
export function applyCommand(state: EngineState, cmd: Command, ppq = 0): { state: EngineState } | { error: string } {
  switch (cmd.type) {
    case "ui.ready":
      return { state };
    case "param.set": {
      const kept = keepParam(cmd.id, cmd.value);
      if (!kept.ok) return { error: kept.error };
      const next = withPresetState(withParam(state, kept.id, kept.value));
      const b = next.build;
      if (!b.on) next.build = { ...b, dropped: false, auto: { ...b.auto, running: false } };
      else if (b.autoPressed && !state.build.autoPressed) {
        const auto = b.auto.running
          ? { ...b.auto, running: false }
          : { running: true, startPpq: state.transport.playing ? nextBar(ppq) : ppq, bars: lengthBars(next) };
        next.build = { ...b, dropped: false, auto };
      } else if (b.drop && !state.build.drop && !state.transport.playing) {
        return { state: landed(next) };
      } else if (state.build.amount >= 0.05 && b.amount < 0.05) next.build = { ...b, dropped: false };
      return { state: next };
    }
    case "param.gesture":
      if (!placeOf(cmd.id)) return { error: `Unknown parameter ${cmd.id}` };
      if (typeof cmd.begin !== "boolean") return { error: "param.gesture needs begin: true or false" };
      return { state };
    case "step.setGrid":
      if (typeof cmd.grid !== "object" || cmd.grid === null) return { error: "step.setGrid needs a grid" };
      return { state: { ...state, step: withGrid(state.step, cmd.grid) } };
    case "step.dice": {
      const { seed, density, group } = cmd;
      if (!Number.isInteger(seed) || seed < 0 || seed > 0xffffffff || !Number.isFinite(density))
        return { error: "step.dice needs a whole seed (0..2^32-1) and a density" };
      if (!(GROUP_IDS as readonly string[]).includes(group)) return { error: `Unknown group ${group}` };
      return { state: { ...state, step: diceStepFx(seed, Math.min(1, Math.max(0, density)), state.step, group as GroupId) } };
    }
    case "preset.load": {
      const chain = resolvePreset(cmd.name);
      if (!chain) return { error: `Unknown preset ${cmd.name}` };
      return { state: { ...state, single: chain, preset: { name: cmd.name, modified: false } } };
    }
    case "transport.setPlaying":
      if (typeof cmd.playing !== "boolean") return { error: "transport.setPlaying needs playing: true or false" };
      return { state: { ...state, transport: { ...state.transport, playing: cmd.playing } } };
    case "transport.setBpm": {
      if (!Number.isFinite(cmd.bpm)) return { error: "transport.setBpm needs a bpm" };
      const bpm = Math.min(INTERNAL_BPM.max, Math.max(INTERNAL_BPM.min, cmd.bpm));
      return { state: { ...state, internalBpm: bpm, transport: { ...state.transport, bpm } } };
    }
  }
}

export function createMockEngine(options: MockOptions = DEFAULT_MOCK): Engine {
  const listeners: { [E in EngineEventName]: Set<(payload: EngineEventMap[E]) => void> } = { state: new Set(), transport: new Set(), spectrum: new Set() };
  const emit = <E extends EngineEventName>(event: E, payload: EngineEventMap[E]) => listeners[event].forEach((fn) => fn(payload));

  let state = freshState();
  if (options.demoBanks) state.build = freshBuild(demoBanks(options.bpm));
  let ppq = 0;
  let landing: number | null = null;
  let release = 0;
  let cancelled = 0;
  const analyser = createMockAnalyser();
  function land() {
    landing = null;
    release = 0;
    state = landed(state);
    analyser.land();
  }

  function accept(next: EngineState) {
    const before = state.build;
    state = next;
    if (!state.transport.playing) ppq = 0;
    const b = state.build;
    if (!b.on) {
      landing = null;
      release = 0;
      return;
    }
    if (b.autoPressed && !before.autoPressed) {
      landing = null;
      cancelled = autoAmount(before.auto, ppq);
      release = before.auto.running ? 0.05 : 0;
    }
    if (b.drop && !before.drop && !before.dropped) {
      if (state.transport.playing) landing = nextBar(ppq);
      else {
        release = 0;
        analyser.land();
      }
    }
    if (!state.transport.playing && landing !== null) land();
  }

  const boot = (cmd: Command) => {
    const r = applyCommand(state, cmd, ppq);
    if ("state" in r) accept(r.state);
  };
  boot({ type: "preset.load", name: options.preset });
  if (options.mode === "build") boot({ type: "param.set", id: "build.on", value: 1 });
  else boot({ type: "param.set", id: "mode", value: MODES.indexOf(options.mode) });
  boot({ type: "param.set", id: "bypass", value: Number(options.bypass) });
  boot({ type: "transport.setBpm", bpm: options.bpm });
  boot({ type: "transport.setPlaying", playing: options.play });
  for (const { id, value } of options.set) boot({ type: "param.set", id: id as ParamId, value });
  if (options.dice !== null) boot({ type: "step.dice", seed: options.dice, density: 0.5, group: "drums" });

  if (options.autoBar !== null && state.build.on) {
    const bars = lengthBars(state);
    ppq = 4 * (Math.min(options.autoBar, bars) - 1);
    state.build.auto = { running: true, startPpq: 0, bars };
  }

  let last = performance.now();
  let lastFrame = last;
  // Commands can arrive on the far side of a bar line between two frames.
  function advance(now: number) {
    const { bpm, playing } = state.transport;
    const dt = (now - last) / 1000;
    ppq = playing ? ppq + (dt / 60) * bpm : 0;
    last = now;
    release = Math.max(0, release - dt);
    if ((landing !== null && ppq >= landing) || autoAmount(state.build.auto, ppq) >= 1) {
      land();
      emit("state", state);
    }
  }
  const tick = () => {
    const now = performance.now();
    advance(now);
    const dt = (now - lastFrame) / 1000;
    lastFrame = now;
    const { bpm, playing } = state.transport;
    emit("transport", { ppq, bpm, playing, source: "internal" });
    emit("spectrum", analyser.frame(state, ppq, playing, dt, cancelled * release / 0.05));
  };
  const timer = options.ticks ? setInterval(tick, 1000 / SPECTRUM_FPS) : null;

  async function send(cmd: Command): Promise<CommandResult> {
    if (options.ticks) advance(performance.now());
    const r = applyCommand(state, cmd, ppq);
    if ("error" in r) return { ok: false, error: r.error };
    const changed = r.state !== state || cmd.type === "ui.ready";
    accept(r.state);
    if (changed) {
      analyser.observe(state);
      emit("state", state);
    }
    return { ok: true };
  }

  function on<E extends EngineEventName>(event: E, listener: (payload: EngineEventMap[E]) => void): Unsubscribe {
    listeners[event].add(listener);
    return () => listeners[event].delete(listener);
  }

  return {
    kind: "mock",
    send,
    on,
    dispose() {
      if (timer) clearInterval(timer);
      for (const set of Object.values(listeners)) set.clear();
    },
  };
}

/** The mock's state reads every parameter the way the engine's does (a test pins it). */
export const paramsOf = (state: EngineState) => Object.fromEntries(PARAMS.map((p) => [p.id, paramOf(state, p.id)]));
