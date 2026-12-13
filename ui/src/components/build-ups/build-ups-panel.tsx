import { buildMacro } from "@shared/build";
import { BUILD_LENGTHS, PARAM_BY_ID, ROLL_RATES, SINGLE_FX_SPECS, type BuildState } from "@shared/contract";
import { useEngine } from "../../state/use-engine";
import { useParam } from "../../state/use-param";
import { Fader } from "../controls/fader";
import { Segmented } from "../controls/segmented";
import { BuildMap, useLanding, useRun } from "./build-run";
import { LeverFx, type LeverHolds } from "./lever-fx";
import { Momentary } from "./momentary";
import { Sampler } from "./sampler";
import "./build-ups.css";

const amountSpec = PARAM_BY_ID.get("build.amount")!;
const lengths = BUILD_LENGTHS.map((label, value) => ({ label, value, title: `${label} bars` }));
const percent = (x: number) => `${Math.round(100 * x)} %`;

function MacroMeters({ amount, dropped, roll }: { amount: number; dropped: boolean; roll: string }) {
  const m = buildMacro(amount);
  const meters = [
    { label: SINGLE_FX_SPECS.filter.label, level: m.filter, text: `HP ${Math.round(20 * 100 ** m.filter)} Hz` },
    { label: "NOISE", level: m.noise, text: percent(m.noise) },
    { label: "ROLL", level: m.rate ? 0.25 + 0.75 * amount : 0, text: m.rate ? `1/${4 * m.rate} · ${roll}` : ROLL_RATES[0] },
    { label: SINGLE_FX_SPECS.verb.label, level: m.verb / 0.6, text: percent(m.verb) },
    { label: SINGLE_FX_SPECS.pitch.label, level: m.pitch / 12, text: `+${Number(m.pitch.toFixed(2))} st` },
  ];
  return (
    <div className="flex min-w-0 flex-1 flex-col justify-between">
      {meters.map(({ label, level, text }) => (
        <div key={label} role="meter" aria-label={label} aria-valuemin={0} aria-valuemax={1} aria-valuenow={dropped ? 0 : level}
          aria-valuetext={dropped ? "Muted" : text} className={dropped ? "text-[var(--dfx-disabled)]" : ""}>
          <div className="flex justify-between gap-1">
            <span className={dropped ? "tracking-widest" : "build-label"}>{label}</span>
            <span className="truncate font-mono" title={text}>{text}</span>
          </div>
          <div className="build-well h-1 p-px">
            <div className="h-full rounded-[1px] bg-current" style={{ width: `${100 * (dropped ? 0 : level)}%` }} />
          </div>
        </div>
      ))}
    </div>
  );
}

function Build({ build, landedHit, onAuto }: { build: BuildState; landedHit: string | null; onAuto: () => void }) {
  const { send } = useEngine();
  const amount = useParam("build.amount");
  const { progress, left } = useRun(build.auto);
  const effective = Math.max(amount.value, progress);
  const action = build.auto.running
    ? `DROP IN ${left} ${left === 1 ? "BAR" : "BARS"} · STOP`
    : landedHit !== null ? `DROP · ${landedHit}` : `START BUILD · ${BUILD_LENGTHS[build.length]} BARS`;
  if (amountSpec.type !== "float") throw new Error("Expected continuous BUILD");
  return (
    <section aria-label={amountSpec.name} className="build-controls flex min-w-0 flex-col gap-1">
      <Momentary id="build.auto" pressed={build.autoPressed} onPress={onAuto} title={action} className="start-build truncate">
        {action}
      </Momentary>
      <div className="flex items-center gap-1">
        <span className="build-label mr-auto">Length</span>
        <Segmented
          param="build.length"
          ariaLabel={PARAM_BY_ID.get("build.length")!.name}
          options={lengths}
          value={build.length}
          segmentWidth={24}
          height={20}
          onChange={(value) => void send({ type: "param.set", id: "build.length", value })}
        />
        <span className="build-label">bars</span>
      </div>
      <div className="flex flex-1 gap-2">
        <div className="flex w-10 flex-col items-center gap-1">
          <Fader
            {...amount}
            value={effective}
            param={amountSpec.id}
            label={amountSpec.name}
            min={amountSpec.min}
            max={amountSpec.max}
            defaultValue={amountSpec.default}
            valueText={percent(effective)}
          />
          <span className="flex h-4 shrink-0 items-baseline gap-0.5 text-[14px] leading-4 font-bold tabular-nums">
            {Math.round(100 * effective)}<span className="text-[11px] text-[var(--muted)]">%</span>
          </span>
        </div>
        <MacroMeters amount={effective} roll={build.rollSound.name} dropped={build.dropped} />
      </div>
    </section>
  );
}

export function BuildUpsPanel({ build, holds }: { build: BuildState; holds: LeverHolds }) {
  const { landedHit, onAuto, onDrop } = useLanding(build);
  return (
    <>
      <BuildMap build={build} flash={landedHit !== null} />
      <div className="build-panels">
        <Sampler build={build} />
        <Build build={build} landedHit={landedHit} onAuto={onAuto} />
        <LeverFx build={build} holds={holds} onDrop={onDrop} />
      </div>
    </>
  );
}
