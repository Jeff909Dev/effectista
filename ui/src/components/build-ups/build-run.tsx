import { autoAmount } from "@shared/build";
import type { BuildState } from "@shared/contract";
import { useEffect, useRef, useState, useSyncExternalStore } from "react";
import { useEngine } from "../../state/use-engine";

/** Only the two live readouts subscribe. A frame between transport ticks keeps the same snapshot. */
export function useRun(auto: BuildState["auto"]) {
  const { frames, clock } = useEngine();
  const progress = useSyncExternalStore(frames.add, () => autoAmount(auto, clock.sync.value));
  const elapsed = Math.min(auto.bars - 1, Math.floor(progress * auto.bars));
  return { progress, bar: elapsed + 1, left: auto.bars - elapsed };
}

/** A run ending early can be STOP or DROP NOW. Neither button stays down until the audio
 * reaches the edge, so remember the local request. Below 5% a manual hit leaves no latch. */
export function useLanding({ auto, dropped, hitSound }: BuildState) {
  const { frames, clock } = useEngine();
  const [landing, setLanding] = useState<{ hit: string } | null>(null);
  const [manualBar, setManualBar] = useState<number | null>(null);
  const previous = useRef({ running: auto.running, dropped });
  const cancelled = useRef(false);
  const { running, startPpq, bars } = auto;

  useEffect(() => {
    const landed = () => {
      setManualBar(null);
      setLanding({ hit: hitSound.name });
    };
    const before = previous.current;
    previous.current = { running, dropped };
    // State and transport arrive separately. Allow a tick of skew at the final bar.
    const { value, perMs } = clock.sync;
    const finished = before.running && !running && !cancelled.current &&
      (manualBar !== null || value + perMs * 50 >= startPpq + bars * 4);
    if (running && !before.running) cancelled.current = false;
    if (finished || (dropped && !before.dropped)) {
      landed();
      return;
    }
    if (running || manualBar === null) return;
    return frames.add(() => {
      if (clock.sync.playing && clock.sync.value < manualBar) return;
      landed();
    });
  }, [running, startPpq, bars, dropped, hitSound.name, manualBar, clock, frames]);

  useEffect(() => {
    if (!landing) return;
    const timer = setTimeout(() => setLanding(null), 1000);
    return () => clearTimeout(timer);
  }, [landing]);

  return {
    landedHit: running ? null : landing?.hit ?? null,
    onAuto: () => {
      cancelled.current = running;
      setManualBar(null);
      setLanding(null);
    },
    onDrop: () => {
      if (!dropped) setManualBar(4 * (Math.floor(clock.sync.value / 4) + 1));
    },
  };
}

export function BuildMap({ build, flash }: { build: BuildState; flash: boolean }) {
  const { clock } = useEngine();
  const playing = useSyncExternalStore(clock.subscribe, () => clock.sync.playing);
  const { auto, hitSound, dropped } = build;
  const { progress, bar } = useRun(auto);
  const status = auto.running ? `BUILD · BAR ${bar} / ${auto.bars}` : flash ? "DROP" : "BUILD · READY";

  return (
    <>
      <div className="build-map" role="group" aria-label="Build map">
        <span className="build-well">ROLL 1/4</span>
        <span className="build-well">1/8</span>
        <span className="build-well text-[#b4b4bc]">1/16</span>
        <span className="build-well text-[var(--foreground)]">1/32</span>
        <span className="build-hit truncate" title={hitSound.name}>{`DROP · ${hitSound.name}`}</span>
      </div>
      {auto.running && playing && (
        <div className="build-track" aria-hidden="true">
          <div className="build-head" style={{ left: `${100 * progress}%` }} />
        </div>
      )}
      <span className="pointer-events-none relative col-start-2 row-start-1 m-1 self-start justify-self-end rounded-[2px] bg-[var(--display)] px-1 font-mono text-[10px] leading-[14px]">
        {status}
      </span>
      {dropped && (
        <div role="status" className="build-well pointer-events-none relative col-start-2 row-start-1 mx-1 mb-8 flex items-center gap-2 self-end justify-self-end p-1 text-[10px] leading-3">
          <strong className="tracking-widest">DROPPED</strong>
          <span className="text-[var(--muted)]">pull BUILD under 5 % to re-arm</span>
        </div>
      )}
    </>
  );
}
