import { LEVER_TYPES, PARAM_BY_ID, type BuildState } from "@shared/contract";
import { useState } from "react";
import { useEngine } from "../../state/use-engine";
import { Select } from "../controls/select";
import { Momentary } from "./momentary";

const types = LEVER_TYPES.map((label) => ({ label, value: label }));

type LeverNumber = 1 | 2 | 3;

/** Keep the UI latch across mode changes, just as the engine keeps each lever's on parameter. */
export function useLeverHolds() {
  const [held, setHeld] = useState({ 1: false, 2: false, 3: false });
  return { held, toggle: (n: LeverNumber) => setHeld((prev) => ({ ...prev, [n]: !prev[n] })) };
}

export type LeverHolds = ReturnType<typeof useLeverHolds>;

function Lever({ n, lever, holds }: { n: LeverNumber; lever: BuildState["levers"][number]; holds: LeverHolds }) {
  const { send } = useEngine();
  const hold = holds.held[n];
  const type = PARAM_BY_ID.get(`build.lever${n}.type`)!;
  const id = `build.lever${n}.on` as const;
  const name = PARAM_BY_ID.get(id)!.name;
  const current = LEVER_TYPES[lever.type]!;

  return (
    <div className="flex min-w-0 flex-col items-center gap-1">
      <Select
        param={type.id}
        ariaLabel={type.name}
        title={`${type.name}: ${current}`}
        height={20}
        className="w-full"
        options={types}
        value={current}
        onChange={(choice) => void send({ type: "param.set", id: type.id, value: LEVER_TYPES.indexOf(choice) })}
      />
      <Momentary id={id} pressed={lever.on} latched={hold} title={`${name}: ${current}`} className="lever" />
      <button
        type="button"
        className="build-button hold h-5 w-full tracking-widest"
        aria-label={`HOLD ${name}`}
        aria-pressed={hold}
        title={`Latch ${current} until the next press`}
        onClick={() => {
          if (hold && lever.on) void send({ type: "param.set", id, value: 0 });
          holds.toggle(n);
        }}
      >
        HOLD
      </button>
    </div>
  );
}

export function LeverFx({ build, holds, onDrop }: { build: BuildState; holds: LeverHolds; onDrop: () => void }) {
  return (
    <section aria-label="Lever FX and drop" className="flex flex-col justify-between">
      <span className="build-label">Lever FX · push to play</span>
      <div className="grid grid-cols-3 gap-2">
        {([1, 2, 3] as const).map((n) => <Lever key={n} n={n} lever={build.levers[n - 1]!} holds={holds} />)}
      </div>
      <Momentary id="build.drop" pressed={build.drop} onPress={onDrop} title="Drop on the next bar and trigger the selected hit" className="drop">
        DROP NOW
      </Momentary>
    </section>
  );
}
