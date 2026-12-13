import { MODE_LABELS, type EngineState } from "@shared/contract";
import { useEffect } from "react";
import type { HostWindow } from "./bridge/connect";
import { BuildUpsPanel } from "./components/build-ups/build-ups-panel";
import { useLeverHolds } from "./components/build-ups/lever-fx";
import { Footer } from "./components/footer";
import { Header } from "./components/header";
import { TooltipLayer } from "./components/overlay/tooltip-layer";
import { SingleChain } from "./components/single/single-chain";
import { SpectrumAxis, SpectrumView } from "./components/spectrogram/spectrogram";
import { StepFxPanel, usePatternSettings } from "./components/step-fx/step-fx-panel";
import { buildFrom, type BuildId } from "./domain/build";
import { EngineContext, useEngine, useEngineConnection } from "./state/use-engine";

const host = window as unknown as HostWindow;

/** Outside the plugin (the mock, the shots) the page is no build: a fixed id as wide as a real one. */
const NO_PLUGIN_BUILD: BuildId = { version: __DFX_VERSION__, build: 412, commit: "0000000" };
const appBuild = buildFrom(host.__JUCE__?.initialisationData, NO_PLUGIN_BUILD);

export function App() {
  const view = useEngineConnection(host);
  return (
    <EngineContext.Provider value={view}>
      <Shell />
      <TooltipLayer />
    </EngineContext.Provider>
  );
}

function Shell() {
  const { state } = useEngine();
  useSpacePassthrough();

  if (!state) {
    return <div className="flex h-full items-center justify-center font-mono text-[11px] tracking-[0.14em] text-[var(--muted)]">CONNECTING</div>;
  }

  return (
    <div className="relative flex h-full flex-col font-sans" style={{ backgroundImage: "var(--dfx-window-grad)" }}>
      <Header state={state} build={appBuild} />
      <Main state={state} />
      <Footer state={state} />
    </div>
  );
}

/** STEP's columns: the rows' names (the axis above them), the steps under the picture, each row's settings. */
const STEP_COLUMNS = "84px minmax(0,1fr) 240px";
/** SINGLE and BUILD UPS share the full-width scrolling picture. */
const SINGLE_COLUMNS = "28px minmax(0,1fr)";

/**
 * The spectrogram above the active panel. The axis and the picture keep their place in the tree across modes, so a switch keeps
 * the picture and only stretches it to its new width.
 */
function Main({ state }: { state: EngineState }) {
  const step = state.mode === "step";
  const build = state.mode === "build";
  const patternSettings = usePatternSettings();
  const holds = useLeverHolds();
  return (
    <main
      data-mode={state.mode}
      aria-label={MODE_LABELS[state.mode]}
      className={`grid min-h-0 flex-1 gap-x-2 px-3 py-2 ${build ? "gap-y-1" : "gap-y-2"}`}
      style={{ gridTemplateColumns: step ? STEP_COLUMNS : SINGLE_COLUMNS, gridTemplateRows: build ? "minmax(0,1fr) 16px auto" : "minmax(0,1fr) auto" }}
    >
      <SpectrumAxis className="col-start-1 row-start-1" />
      <SpectrumView
        className="col-start-2 row-start-1"
        pattern={step ? state.step : null}
        run={build && state.build.auto.running ? { startPpq: state.build.auto.startPpq, bars: state.build.auto.bars } : null}
        standalone={state.standalone}
      />
      {build && <BuildUpsPanel build={state.build} holds={holds} />}
      {step && <StepFxPanel fx={state.step} settings={patternSettings} />}
      {state.mode === "single" && <SingleChain single={state.single} className="col-span-full row-start-2" />}
    </main>
  );
}

const isTextEntry = (el: Element | null) =>
  el instanceof HTMLInputElement || el instanceof HTMLTextAreaElement || (el instanceof HTMLElement && el.isContentEditable);

/**
 * Space belongs to the DAW's transport. A control focused by a click would
 * otherwise eat it, so Space drops that focus and lets the event through untouched. A control
 * reached with the keyboard keeps Space, because the user is operating the plugin on purpose.
 */
function useSpacePassthrough() {
  useEffect(() => {
    let lastInput: "pointer" | "keyboard" = "pointer";
    const onPointerDown = () => {
      lastInput = "pointer";
    };
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === "Tab" || e.key.startsWith("Arrow")) {
        lastInput = "keyboard";
        return;
      }
      if (e.key !== " ") return;
      const el = document.activeElement;
      if (isTextEntry(el) || (lastInput === "keyboard" && el && el !== document.body)) return;
      if (el instanceof HTMLElement) el.blur();
    };
    document.addEventListener("pointerdown", onPointerDown, true);
    document.addEventListener("keydown", onKeyDown, true);
    return () => {
      document.removeEventListener("pointerdown", onPointerDown, true);
      document.removeEventListener("keydown", onKeyDown, true);
    };
  }, []);
}
