import { buildMacro } from "@shared/build";
import { PARAMS, ROLL_RATES, type Command, type ParamId } from "@shared/contract";
import { act, createContext } from "react";
import { createRoot, type Root } from "react-dom/client";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { freshState } from "./bridge/mock";
import { demoBanks, freshBuild } from "./bridge/mock/banks";
import { createTransportClock, createTransportReadout } from "./transport/clock";

const sent: Command[] = [];
const painters = new Set<() => void>();
const view = {
  state: freshState(),
  send: (cmd: Command) => { sent.push(cmd); },
  frames: {
    add(paint: () => void) {
      painters.add(paint);
      return () => painters.delete(paint);
    },
  },
  clock: createTransportClock(),
  readout: createTransportReadout(),
};
vi.mock("./state/use-engine", () => ({
  EngineContext: createContext(null),
  useEngine: () => view,
  useEngineConnection: () => view,
}));
vi.mock("./components/footer", () => ({ Footer: () => null }));
vi.mock("./components/overlay/tooltip-layer", () => ({ TooltipLayer: () => null }));
vi.mock("./components/spectrogram/spectrogram", () => ({ SpectrumAxis: () => null, SpectrumView: () => null }));
vi.mock("./components/single/single-chain", () => ({ SingleChain: () => null }));

// Node, like app.test.tsx. Route events through React's delegated listeners on the root.
const nodes: HostNode[] = [];
class HostNode extends EventTarget {
  nodeType = 1;
  ownerDocument = doc;
  style = { setProperty() {}, removeProperty() {} };
  attrs = new Map<string, string>();
  textContent = "";
  constructor(readonly tagName: string) {
    super();
    nodes.push(this);
  }
  setAttribute(name: string, value: string) { this.attrs.set(name, String(value)); }
  removeAttribute(name: string) { this.attrs.delete(name); }
  appendChild() {}
  insertBefore() {}
  removeChild() {}
  setPointerCapture() {}
  hasPointerCapture() { return false; }
  async fire(type: string, props = {}) {
    const event = Object.assign(new Event(type, { bubbles: true, cancelable: true }), { button: 0, pointerId: 1 }, props);
    Object.defineProperty(event, "target", { value: this });
    await act(() => { container.dispatchEvent(event); });
  }
}
const doc = Object.assign(new EventTarget(), {
  createElement: (tag: string): HostNode => new HostNode(tag),
  createElementNS: (_ns: string, tag: string): HostNode => new HostNode(tag),
  createTextNode: (text: string) => ({ nodeValue: text }),
});
let root: Root;
let container: HostNode;
async function draw() {
  const { App } = await import("./app");
  await act(() => root.render(<App />));
}
beforeEach(async () => {
  nodes.length = sent.length = 0;
  vi.stubGlobal("document", doc);
  vi.stubGlobal("window", Object.assign(new EventTarget(), { document: doc, HTMLIFrameElement: class {} }));
  vi.stubGlobal("IS_REACT_ACT_ENVIRONMENT", true);
  vi.stubGlobal("cancelAnimationFrame", vi.fn());
  vi.stubGlobal("requestAnimationFrame", () => 1);
  container = new HostNode("div");
  root = createRoot(container as unknown as HTMLElement);
  view.state = freshState();
  view.state.mode = "build";
  view.state.build = { ...freshBuild(demoBanks(view.state.internalBpm)), on: true };
  view.clock = createTransportClock();
  await draw();
});
afterEach(async () => {
  await act(() => root.unmount());
  vi.unstubAllGlobals();
});

function find(attr: string, value: string, text?: string) {
  const node = nodes.find((n) => n.attrs.get(attr) === value && (text === undefined || n.textContent === text));
  expect(node, [attr, value, text].join(" ")).toBeDefined();
  return node!;
}
const control = (id: ParamId) => find("data-param", id);
const set = (id: ParamId, value: number) => ({ type: "param.set", id, value });
const gesture = (id: ParamId, begin: boolean) => ({ type: "param.gesture", id, begin });
const momentary = (id: ParamId, value = 1) => [gesture(id, true), set(id, value), set(id, 0), gesture(id, false)];

it("selects the effective mode and turns BUILD UPS off for either base mode", async () => {
  const build = find("role", "radio", "BUILD UPS");
  expect(build.attrs.get("aria-checked")).toBe("true");
  await find("role", "radio", "STEP FX").fire("click");
  await build.fire("click");
  await find("role", "radio", "SINGLE").fire("click");
  expect(sent).toEqual([set("build.on", 0), set("mode", 1), set("build.on", 1), set("build.on", 0), set("mode", 0)]);
});

it("names all BUILD UPS parameters from the contract", () => {
  for (const spec of PARAMS.filter((p) => p.version === 2)) {
    expect(control(spec.id).attrs.get("aria-label"), spec.id).toBe(spec.name);
  }
});

it.each(["pointerup", "pointercancel"])("brackets a pad down and %s in one gesture", async (end) => {
  const pad = control("sampler.pad.a");
  await pad.fire("pointerdown");
  expect(sent).toEqual(momentary("sampler.pad.a").slice(0, 2));
  await pad.fire(end);
  await pad.fire("lostpointercapture");
  expect(sent).toEqual(momentary("sampler.pad.a"));
});

it.each([" ", "Enter"])("holds a pad for key %j without retriggering on repeat", async (key) => {
  const pad = control("sampler.pad.b");
  await pad.fire("keydown", { key });
  await pad.fire("keydown", { key, repeat: true });
  await pad.fire("keyup", { key });
  expect(sent).toEqual(momentary("sampler.pad.b"));
});

it("sets the roll's contract index until release", async () => {
  const roll = find("data-param", "sampler.roll", "2/3");
  await roll.fire("pointerdown");
  await roll.fire("pointerup");
  expect(sent).toEqual(momentary("sampler.roll", ROLL_RATES.indexOf("2/3")));
});

it.each(["pointerup", "pointercancel"])("releases a momentary lever on %s", async (end) => {
  for (const n of [1, 2, 3] as const) {
    const id = `build.lever${n}.on` as const;
    const lever = control(id);
    await lever.fire("pointerdown");
    expect(sent.splice(0)).toEqual(momentary(id).slice(0, 2));
    await lever.fire(end);
    expect(sent.splice(0)).toEqual(momentary(id).slice(2));
  }
});

it("latches only the lever with HOLD and toggles it on successive presses", async () => {
  const lever = control("build.lever2.on");
  const hold = find("aria-label", "HOLD LEVER 2");
  await hold.fire("click");
  expect(hold.attrs.get("aria-pressed")).toBe("true");
  expect(find("aria-label", "HOLD LEVER 1").attrs.get("aria-pressed")).toBe("false");
  for (const on of [true, false]) {
    await lever.fire("pointerdown");
    await lever.fire("pointerup");
    await lever.fire("click");
    expect(sent.splice(0)).toEqual([set("build.lever2.on", Number(on))]);
    view.state.build.levers[1]!.on = on;
    await draw();
    expect(lever.attrs.get("aria-pressed")).toBe(String(on));
  }
  await hold.fire("click");
  await lever.fire("pointerdown");
  await lever.fire("pointerup");
  expect(sent).toEqual(momentary("build.lever2.on"));
});

it("brackets START BUILD and STOP in one gesture per press", async () => {
  for (const running of [false, true]) {
    view.state.build.auto.running = running;
    await draw();
    const button = control("build.auto");
    await button.fire("pointerdown");
    expect(sent).toEqual(momentary("build.auto").slice(0, 2));
    await button.fire("pointerup");
    expect(sent.splice(0)).toEqual(momentary("build.auto"));
  }
});

it("holds DROP only until release and displays the re-arm instruction", async () => {
  const drop = control("build.drop");
  expect(drop.textContent).toBe("DROP NOW");
  await drop.fire("pointerdown");
  expect(sent).toEqual(momentary("build.drop").slice(0, 2));
  await drop.fire("pointerup");
  expect(sent).toEqual(momentary("build.drop"));
  view.state.build.dropped = true;
  await draw();
  expect(nodes.map((n) => n.textContent)).toEqual(expect.arrayContaining(["DROPPED", "pull BUILD under 5 % to re-arm"]));
});

it("wraps bank arrows at the displayed bank even when automation exceeds the bank count", async () => {
  await find("title", "Previous bank").fire("click");
  view.state.build.bank = 63;
  view.state.build.bankIndex = 10;
  await draw();
  await find("title", "Next bank").fire("click");
  expect(sent).toEqual([set("sampler.bank", 10), set("sampler.bank", 0)]);
});

it("follows the bank kind, sync, seconds and missing user pads", async () => {
  const b = view.state.build;
  for (const i of [0, 4, 10]) {
    b.bankIndex = i;
    const bank = b.banks[i]!;
    bank.pads[0]!.loaded = false;
    bank.pads[1]!.bpm = 127;
    bank.pads[2]!.bpm = null;
    bank.pads[2]!.seconds = 0.483;
    await draw();
    expect(nodes.map((n) => n.textContent)).toEqual(expect.arrayContaining([bank.name, bank.kind.toUpperCase(), "MISSING", "SYNC 127", "0.48 s"]));
  }
});

it.each([
  ["roll", "ROLL SOUND", "909 CLAP", "909 CLOSED HAT", 1],
  ["hit", "DROP HIT", "909 CRASH", "909 CRASH 2", 2],
] as const)("picks a %s bank and pad together and keeps them across browsing", async (kind, label, initial, name, pad) => {
  const b = view.state.build;
  const radio = (sound: string) => find("aria-label", `${label} ${sound}`);
  expect(radio(initial).attrs.get("aria-checked")).toBe("true");
  b.bankIndex = 1;
  await draw();
  const pick = radio(name);
  expect(pick.attrs.get("role")).toBe("radio");
  expect(pick.attrs.get("data-param")).toBe(`build.${kind}.pad`);
  expect(pick.attrs.get("aria-checked")).toBe("false");
  await pick.fire("click");
  expect(sent).toEqual([set(`build.${kind}.bank`, 1), set(`build.${kind}.pad`, pad)]);
  b[`${kind}Sound`] = { bank: 1, pad, name, loaded: true };
  for (const bank of [1, 0, 1]) {
    b.bankIndex = bank;
    await draw();
    const checked = nodes.filter((n) => n.attrs.get("data-param") === `build.${kind}.pad` && n.attrs.get("aria-checked") === "true");
    expect(checked.map((n) => n.attrs.get("aria-label"))).toEqual(bank === 1 ? [`${label} ${name}`] : []);
  }
});

it("names the chosen hit in the map while browsing another bank", async () => {
  view.state.build.hitSound = { bank: 6, pad: 2, name: "SUB BOOM", loaded: true };
  await draw();
  find("aria-label", "Build map");
  expect(nodes.map((n) => n.textContent)).toEqual(expect.arrayContaining(["ROLL 1/4", "1/8", "1/16", "1/32", "DROP · SUB BOOM"]));
});

it("shows the five macro readings, including all roll divisions", async () => {
  view.state.build.rollSound = { bank: 2, pad: 2, name: "CLASSIC SNARE", loaded: true };
  for (const amount of [0, 0.25, 0.64, 0.75, 0.875, 1]) {
    view.state.build.amount = amount;
    await draw();
    const m = buildMacro(amount);
    const values = [`HP ${Math.round(20 * 100 ** m.filter)} Hz`, `${Math.round(100 * m.noise)} %`, m.rate ? `1/${4 * m.rate} · CLASSIC SNARE` : "OFF", `${Math.round(100 * m.verb)} %`, `+${m.pitch} st`];
    expect(nodes.filter((n) => n.attrs.get("role") === "meter").map((n) => n.attrs.get("aria-valuetext"))).toEqual(values);
  }
});

it("sends a complete gesture for BUILD keyboard steps and double-click reset", async () => {
  const slider = control("build.amount");
  await slider.fire("keydown", { key: "ArrowUp", shiftKey: true });
  await slider.fire("dblclick");
  const change = (v: number) => [gesture("build.amount", true), set("build.amount", v), gesture("build.amount", false)];
  expect(sent).toEqual([...change(0.1), ...change(0)]);
});

async function tick(ppq: number) {
  await act(() => {
    view.clock.update({ ...view.state.transport, ppq, playing: true }, 0);
    painters.forEach((paint) => paint());
  });
}

it("counts down from the armed start, keeping this run's length when LENGTH changes", async () => {
  const button = control("build.auto");
  expect(button.textContent).toBe("START BUILD · 8 BARS");
  expect(nodes.some((n) => n.textContent === "BUILD · READY")).toBe(true);
  view.state.build.auto = { running: true, startPpq: 4, bars: 8 };
  await draw();
  await tick(-0.1);
  expect(button.textContent).toBe("DROP IN 8 BARS · STOP");
  await find("role", "radio", "16").fire("click");
  expect(sent).toEqual([set("build.length", 2)]);
  view.state.build.length = 2;
  await draw();
  await tick(24);
  expect(button.textContent).toBe("DROP IN 3 BARS · STOP");
  expect(nodes.some((n) => n.textContent === "BUILD · BAR 6 / 8")).toBe(true);
  await tick(32);
  expect(button.textContent).toBe("DROP IN 1 BAR · STOP");
  view.state.build.auto.running = false;
  await draw();
  expect(button.textContent).toBe("START BUILD · 16 BARS");
});

it("shows the greater of the fader and the ramp without writing automation", async () => {
  view.state.build.amount = 0.5;
  view.state.build.auto = { running: true, startPpq: 4, bars: 8 };
  await draw();
  await tick(12);
  expect(control("build.amount").attrs.get("aria-valuenow")).toBe("0.5");
  await tick(28);
  expect(control("build.amount").attrs.get("aria-valuenow")).toBe("0.75");
  expect(find("aria-label", "ROLL").attrs.get("aria-valuetext")).toBe("1/16 · 909 CLAP");
  expect(sent).toEqual([]);
});

it("flashes the hit for a second after the last bar", async () => {
  vi.useFakeTimers();
  try {
    view.state.build.auto = { running: true, startPpq: 4, bars: 8 };
    await draw();
    await tick(36);
    view.state.build.auto.running = false;
    await draw();
    await act(() => { vi.advanceTimersByTime(100); });
    expect(control("build.auto").textContent).toBe("DROP · 909 CRASH");
    expect(nodes.some((n) => n.textContent === "DROP")).toBe(true);
    await act(() => { vi.advanceTimersByTime(1100); });
    expect(control("build.auto").textContent).toBe("START BUILD · 8 BARS");
  } finally {
    vi.useRealTimers();
  }
});

it("flushes the last drag value on pointer release", async () => {
  const slider = control("build.amount");
  await slider.fire("pointerdown", { clientY: 200 });
  await slider.fire("pointermove", { button: -1, clientY: 125 });
  await slider.fire("pointerup");
  expect(sent).toEqual([gesture("build.amount", true), set("build.amount", 0.5), gesture("build.amount", false)]);
});

it("groups wheel ticks into a single BUILD gesture", async () => {
  vi.useFakeTimers();
  try {
    const slider = control("build.amount");
    for (let i = 0; i < 2; i++) {
      await act(() => { slider.dispatchEvent(Object.assign(new Event("wheel"), { deltaY: -1 })); });
    }
    await act(() => { vi.advanceTimersByTime(310); });
    expect(sent).toEqual([gesture("build.amount", true), set("build.amount", 0.02), gesture("build.amount", false)]);
  } finally {
    vi.useRealTimers();
  }
});

it("releases a held pad on window blur and a roll when the mode changes", async () => {
  await control("sampler.pad.d").fire("pointerdown");
  window.dispatchEvent(new Event("blur"));
  await control("sampler.roll").fire("pointerdown");
  view.state.mode = "single";
  await draw();
  expect(sent).toEqual([...momentary("sampler.pad.d"), ...momentary("sampler.roll")]);
});
