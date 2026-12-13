import type { BuildState } from "./contract";

/** The tick and the armed run use the same delayed quarter-note position. */
export function autoAmount({ running, startPpq, bars }: BuildState["auto"], ppq: number) {
  return running ? Math.min(1, Math.max(0, (ppq - startPpq) / (4 * bars))) : 0;
}

/** BUILD before the levers, for smoothed b in [0, 1]. See contract.ts § BUILD UPS. */
export function buildMacro(b: number) {
  const clamp = (x: number) => Math.min(1, Math.max(0, x));
  return {
    filter: b,
    noise: clamp((b - 0.25) / 0.75),
    rate: b < 0.02 ? 0 : b < 0.5 ? 1 : b < 0.75 ? 2 : b < 0.875 ? 4 : 8,
    rollDb: -18 + 18 * b,
    verb: 0.6 * b * b,
    pitch: 12 * clamp(4 * b - 3) ** 2,
  };
}
