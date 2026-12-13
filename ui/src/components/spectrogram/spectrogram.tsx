import { SPECTRUM_DB, SPECTRUM_WINDOW_SECONDS, STEP_RATE_BEATS, type SpectrumFrame, type StepFx } from "@shared/contract";
import { useEffect, useLayoutEffect, useRef, useState, type RefObject } from "react";
import { PRODUCT_NAME } from "../../domain/product";
import { useEngine } from "../../state/use-engine";
import { SIDE_TONES, STEREO_TONE } from "../../theme/tones";
import { spanPhase } from "../../transport/clock";
import { AXIS_TICKS, beatLines, deviceSize, hzFraction, SCROLL_SECONDS, sweepX, type DeviceSize } from "./geometry";
import { createPainter, type Advance, type Compare, type Painter } from "./painter";

/** The playhead's amber, while the transport plays. */
const PLAYHEAD = "#F59E0B";
/** A frame without its own ppq sits half an analysis window behind the clock: the window's centre. */
const HALF_WINDOW_MS = (SPECTRUM_WINDOW_SECONDS / 2) * 1000;
/** Frames of silence at the input before the picture says how to get sound into it. */
const QUIET_FRAMES = 15;

type Pattern = Pick<StepFx, "steps" | "rate">;
/** The pattern's length in beats (shared/step-fx.ts's patternBeats, on the two fields it reads). */
const patternBeats = (p: Pattern) => p.steps * STEP_RATE_BEATS[p.rate];

/** The picture's compare, kept for a prototype: `?compare=split` draws the input above the output. */
export const COMPARE: Compare = new URLSearchParams(globalThis.location?.search ?? "").get("compare") === "split" ? "split" : "ghost";

/** The canvas box's size in whole device pixels, measured at device resolution. */
function useDeviceBox(ref: RefObject<HTMLDivElement | null>): DeviceSize | null {
  const [size, setSize] = useState<DeviceSize | null>(null);
  useLayoutEffect(() => {
    const box = ref.current;
    if (!box) return;
    const measure = (entry?: ResizeObserverEntry) => {
      const rect = box.getBoundingClientRect();
      const dp = entry?.devicePixelContentBoxSize?.[0];
      const next = deviceSize(rect.width, rect.height, window.devicePixelRatio || 1, dp ? { width: dp.inlineSize, height: dp.blockSize } : undefined);
      setSize((prev) => (prev && prev.width === next.width && prev.height === next.height && prev.dpr === next.dpr ? prev : next));
    };
    const observer = new ResizeObserver((entries) => measure(entries[0]));
    try {
      observer.observe(box, { box: "device-pixel-content-box" });
    } catch {
      observer.observe(box);
    }
    measure();
    return () => observer.disconnect();
  }, [ref]);
  return size;
}

/** Sets a canvas to `size`, stretching what it showed into the new size so a resize keeps the picture. */
function resizeKeeping(canvas: HTMLCanvasElement, size: DeviceSize) {
  if (canvas.width === size.width && canvas.height === size.height) return;
  const had = canvas.width > 0 && canvas.height > 0 ? document.createElement("canvas") : null;
  if (had) {
    had.width = canvas.width;
    had.height = canvas.height;
    had.getContext("2d")?.drawImage(canvas, 0, 0);
  }
  canvas.width = size.width;
  canvas.height = size.height;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.fillStyle = "#0a0a0c";
  ctx.fillRect(0, 0, size.width, size.height);
  if (had && size.width > 0 && size.height > 0) ctx.drawImage(had, 0, 0, size.width, size.height);
}

/** BUILD UPS's run: one pass from its first bar to the drop. */
type Run = { startPpq: number; bars: number };
/** A run sweeps the picture's columns over the build map's timed stages only: the map keeps its last
 * `--hit-width` plus `--map-gap` (build-ups.css, on main[data-mode=build]) for the DROP label. */
type ShownRun = Run & { width: number };
function runWidth(box: HTMLElement | null, size: DeviceSize): number {
  if (!box) return size.width;
  const css = getComputedStyle(box);
  const reserve = (parseFloat(css.getPropertyValue("--hit-width")) || 0) + (parseFloat(css.getPropertyValue("--map-gap")) || 0);
  return Math.max(1, Math.round(size.width - reserve * size.dpr));
}
/** Where a run's write head is: 0 at its first bar, just short of 1 at the drop. */
const runPhase = (ppq: number, run: Run) => Math.min(Math.max((ppq - run.startPpq) / (run.bars * 4), 0), 0.999999);

/** The step edges (STEP's pattern) or bar edges (a BUILD UPS run) over the picture while it sweeps, and the write head. */
function drawHead(ctx: CanvasRenderingContext2D, size: DeviceSize, pattern: Pattern | null, run: ShownRun | null, x: number | null) {
  ctx.clearRect(0, 0, size.width, size.height);
  if ((!pattern && !run) || x === null) return;
  const edges = run ? run.bars : pattern!.steps;
  const span = run ? run.width : size.width;
  const perBeat = run ? 1 : Math.round(1 / STEP_RATE_BEATS[pattern!.rate]);
  for (let s = 1; s < edges; s++) {
    ctx.fillStyle = s % perBeat === 0 ? "rgba(10,10,12,0.8)" : "rgba(10,10,12,0.4)";
    ctx.fillRect(Math.round((s * span) / edges), 0, 1, size.height);
  }
  ctx.fillStyle = PLAYHEAD;
  ctx.fillRect(Math.min(x, size.width - Math.max(1, Math.round(size.dpr))), 0, Math.max(1, Math.round(size.dpr)), size.height);
}

const isQuiet = (frame: SpectrumFrame) => frame.input.rms === 0 || frame.input.bands.every((b) => b <= SPECTRUM_DB.floor + 3);

type SpectrumViewProps = {
  /** STEP's pattern: while the transport plays the picture sweeps over it, each step's sound above its column. Null in SINGLE: the picture scrolls. */
  pattern: Pattern | null;
  /** A BUILD UPS run while it goes: the picture sweeps once across its bars, each stage's sound above its part of the build map. */
  run?: Run | null;
  standalone: boolean;
  className?: string;
};

/**
 * The centrepiece: a log-frequency spectrogram of the output, with the input as a ghost where the
 * effect took sound away, and under it the in/out strip, the input above its centre line and the
 * output below. In SINGLE it scrolls, the newest frame at the right edge; in STEP, while the
 * transport plays, it sweeps across the pattern so each step's effect lands above its grid column.
 * Frames come straight from the spectrum feed, never through React state.
 */
export function SpectrumView({ pattern, run = null, standalone, className = "" }: SpectrumViewProps) {
  const { spectrum, clock } = useEngine();
  const specBox = useRef<HTMLDivElement>(null);
  const stripBox = useRef<HTMLDivElement>(null);
  const specCanvas = useRef<HTMLCanvasElement>(null);
  const stripCanvas = useRef<HTMLCanvasElement>(null);
  const headCanvas = useRef<HTMLCanvasElement>(null);
  const spec = useDeviceBox(specBox);
  const strip = useDeviceBox(stripBox);
  // Quiet until a frame says otherwise: a stopped Standalone shows how to get sound from its first paint.
  const [quiet, setQuiet] = useState(true);
  const quietShown = useRef(true);
  const painter = useRef<Painter | null>(null);
  const patternRef = useRef(pattern);
  const runRef = useRef<ShownRun | null>(null);

  // The latest pattern for the frame handler, and the strip's beat lines for the sweep.
  const steps = pattern?.steps;
  const rate = pattern?.rate;
  const runStart = run?.startPpq;
  const runBars = run?.bars;
  useEffect(() => {
    patternRef.current = steps && rate ? { steps, rate } : null;
    runRef.current = runStart !== undefined && runBars && spec ? { startPpq: runStart, bars: runBars, width: runWidth(specBox.current, spec) } : null;
    const r = runRef.current;
    if (spec) painter.current?.setGrid(r ? beatLines(r.bars * 4, r.width) : steps && rate ? beatLines(patternBeats({ steps, rate }), spec.width) : []);
  }, [steps, rate, runStart, runBars, spec]);

  useEffect(() => {
    const [specEl, stripEl, headEl] = [specCanvas.current, stripCanvas.current, headCanvas.current];
    if (!spec || !strip || !specEl || !stripEl || !headEl) return;
    resizeKeeping(specEl, spec);
    resizeKeeping(stripEl, { ...strip, width: spec.width });
    headEl.width = spec.width;
    headEl.height = spec.height;
    const [specCtx, stripCtx, headCtx] = [specEl.getContext("2d"), stripEl.getContext("2d"), headEl.getContext("2d")];
    if (!specCtx || !stripCtx || !headCtx) return;
    const p = createPainter(specCtx, stripCtx, COMPARE);
    const shown = patternRef.current;
    const shownRun = runRef.current;
    p.setGrid(shownRun ? beatLines(shownRun.bars * 4, shownRun.width) : shown ? beatLines(patternBeats(shown), spec.width) : []);
    painter.current = p;
    let lastPpq: number | null = null;
    let headAt: number | null = null;
    let quietFrames = quietShown.current ? QUIET_FRAMES : 0;
    const unsubscribe = spectrum.subscribe((frame, now) => {
      const { playing, perMs } = clock.sync;
      const ppq = frame.ppq ?? clock.at(now) - HALF_WINDOW_MS * perMs;
      const pat = patternRef.current;
      const r = runRef.current;
      let advance: Advance;
      if (r && playing) {
        advance = { kind: "sweep", x: sweepX(runPhase(ppq, r), r.width) };
      } else if (pat && playing) {
        advance = { kind: "sweep", x: sweepX(spanPhase(ppq, patternBeats(pat)), spec.width) };
      } else {
        const crossed = playing && lastPpq !== null && Math.floor(ppq) > Math.floor(lastPpq);
        advance = { kind: "scroll", line: crossed ? (Math.floor(ppq) % 4 === 0 ? "bar" : "beat") : null };
      }
      lastPpq = ppq;
      p.frame(frame, advance);
      const head = advance.kind === "sweep" ? advance.x : null;
      if (head !== headAt) drawHead(headCtx, spec, pat, r, head);
      headAt = head;
      // The hint goes with the first frame of sound and comes back after QUIET_FRAMES of silence.
      quietFrames = isQuiet(frame) ? quietFrames + 1 : 0;
      const nowQuiet = quietFrames >= QUIET_FRAMES;
      if (nowQuiet !== quietShown.current) {
        quietShown.current = nowQuiet;
        setQuiet(nowQuiet);
      }
    });
    return () => {
      unsubscribe();
      painter.current = null;
    };
  }, [spec, strip, spectrum, clock]);

  const box = (size: DeviceSize | null) => (size ? { width: size.width / size.dpr, height: size.height / size.dpr } : { width: 0, height: 0 });
  const specCss = box(spec);
  return (
    <div className={`flex min-h-0 min-w-0 flex-col gap-1 ${className}`}>
      <div
        ref={specBox}
        data-spectrogram={COMPARE}
        title={`The output over the last ${SCROLL_SECONDS} seconds, low notes at the bottom and highs at the top. ${
          COMPARE === "ghost" ? "Where the effect takes sound away, the input shows through in grey-blue" : "The input above, the output below"
        }. Where the sound is wide in stereo (PAN, WIDTH, AUTO), it turns lime`}
        className="relative min-h-0 flex-1 overflow-hidden rounded-[var(--stp-radius-sm)]"
        style={{ background: "var(--display)", boxShadow: "var(--stp-relief-down)" }}
      >
        <canvas ref={specCanvas} aria-hidden="true" className="absolute top-0 left-0" style={specCss} />
        <canvas ref={headCanvas} aria-hidden="true" className="absolute top-0 left-0" style={specCss} />
        <AxisLines />
        <Legend />
        {quiet && (
          <div className="absolute inset-0 flex items-center justify-center px-3 text-center font-mono text-[11px] text-[var(--muted)]">
            {standalone ? `Press Play: ${PRODUCT_NAME} plays its demo loop through the effects` : `Play the track: the picture shows what ${PRODUCT_NAME} does to it`}
          </div>
        )}
      </div>
      <div
        ref={stripBox}
        data-strip
        title="The input above the line, the output below it: how loud each one plays"
        className="relative h-6 shrink-0 overflow-hidden rounded-[var(--stp-radius-sm)]"
        style={{ background: "var(--display)", boxShadow: "var(--stp-relief-down)" }}
      >
        <canvas ref={stripCanvas} aria-hidden="true" className="absolute top-0 left-0" style={{ width: specCss.width, height: box(strip).height }} />
      </div>
    </div>
  );
}

/** Where the axis's lines sit, as shares of the plot from its top, in each half for the split. */
const tickTops = (hz: number): number[] => {
  const f = hzFraction(hz);
  return COMPARE === "ghost" ? [1 - f] : [(1 - f) / 2, 0.5 + (1 - f) / 2];
};

/** A faint line across the picture at each named frequency. */
function AxisLines() {
  return (
    <>
      {AXIS_TICKS.flatMap(({ hz }) =>
        tickTops(hz).map((top) => (
          <div key={`${hz}-${top}`} aria-hidden="true" className="pointer-events-none absolute right-0 left-0 h-px" style={{ top: `${top * 100}%`, background: "rgba(255,255,255,0.07)" }} />
        )),
      )}
    </>
  );
}

/** What the colours are: the output's tone, and the input's, in the top right corner (in each half for the split). */
function Legend() {
  const chip = "rounded-[var(--stp-radius-sm)] bg-[var(--display)] px-1 font-mono text-[10px] font-semibold leading-[14px] tracking-[0.14em]";
  if (COMPARE === "split")
    return (
      <>
        <span className={`pointer-events-none absolute top-1 right-1 ${chip}`} style={{ color: SIDE_TONES.input.peak }}>
          IN
        </span>
        <span className={`pointer-events-none absolute top-[calc(50%+4px)] right-1 ${chip}`} style={{ color: SIDE_TONES.output.peak }}>
          OUT
        </span>
      </>
    );
  return (
    <span className="pointer-events-none absolute top-1 left-1 flex gap-0.5">
      <span className={chip} style={{ color: SIDE_TONES.output.peak }}>
        OUT
      </span>
      <span className={chip} style={{ color: SIDE_TONES.input.peak }}>
        IN
      </span>
      <span className={chip} style={{ color: STEREO_TONE }}>
        STEREO
      </span>
    </span>
  );
}

/**
 * The frequency axis, left of the picture: 100, 1k and 10k at their rows (in each half for the
 * split), and beside the strip which half is which. It is as tall as SpectrumView and laid out the
 * same, so its labels sit on the picture's lines.
 */
export function SpectrumAxis({ className = "" }: { className?: string }) {
  return (
    <div aria-hidden="true" className={`flex min-h-0 flex-col gap-1 ${className}`}>
      <div className="relative min-h-0 flex-1">
        {AXIS_TICKS.flatMap(({ hz, label }) =>
          tickTops(hz).map((top) => (
            <span key={`${hz}-${top}`} className="absolute right-0 -translate-y-1/2 font-mono text-[10px] leading-none text-[var(--muted)]" style={{ top: `${top * 100}%` }}>
              {label}
            </span>
          )),
        )}
      </div>
      <div className="flex h-6 shrink-0 flex-col items-end justify-center font-mono text-[10px] leading-[11px] font-semibold tracking-[0.14em]">
        <span style={{ color: SIDE_TONES.input.peak }}>IN</span>
        <span style={{ color: SIDE_TONES.output.peak }}>OUT</span>
      </div>
    </div>
  );
}
