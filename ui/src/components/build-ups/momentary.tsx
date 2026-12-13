import { PARAM_BY_ID, type BuildParamId } from "@shared/contract";
import { useCallback, useEffect, useRef, type ReactNode } from "react";
import { useEngine } from "../../state/use-engine";
import { VARIANT_STYLE } from "../controls/button";

type MomentaryProps = {
  id: BuildParamId;
  value?: number;
  pressed: boolean;
  latched?: boolean;
  onPress?: () => void;
  title: string;
  className: string;
  children?: ReactNode;
};

/** Send both edges immediately, even when a press lasts less than a frame. */
export function Momentary({ id, value = 1, pressed, latched, onPress, title, className, children }: MomentaryProps) {
  const { send } = useEngine();
  const held = useRef<number | string | null>(null);
  const stop = useCallback(function stop() {
    if (held.current === null) return;
    window.removeEventListener("blur", stop);
    held.current = null;
    void send({ type: "param.set", id, value: 0 });
    void send({ type: "param.gesture", id, begin: false });
  }, [id, send]);

  useEffect(() => stop, [stop]);
  const release = (source: number | string) => {
    if (source === held.current) stop();
  };
  const press = (source: number | string) => {
    if (held.current !== null) return;
    onPress?.();
    if (latched) {
      void send({ type: "param.set", id, value: Number(!pressed) });
      return;
    }
    held.current = source;
    window.addEventListener("blur", stop);
    void send({ type: "param.gesture", id, begin: true });
    void send({ type: "param.set", id, value });
  };

  return (
    <button
      type="button"
      data-param={id}
      aria-label={PARAM_BY_ID.get(id)!.name}
      aria-description={title}
      aria-pressed={pressed}
      title={title}
      className={`build-button momentary ${className}`}
      style={id === "build.auto" ? VARIANT_STYLE.primary : id === "build.drop" ? VARIANT_STYLE.secondary : undefined}
      onPointerDown={(e) => {
        if (e.button !== 0) return;
        e.preventDefault();
        e.currentTarget.setPointerCapture(e.pointerId);
        press(e.pointerId);
      }}
      onPointerMove={(e) => { if (e.button === 0) release(e.pointerId); }}
      onPointerUp={(e) => release(e.pointerId)}
      onPointerCancel={(e) => release(e.pointerId)}
      onLostPointerCapture={(e) => release(e.pointerId)}
      onKeyDown={(e) => {
        if (e.key !== " " && e.key !== "Enter") return;
        e.preventDefault();
        if (!e.repeat) press(e.key);
      }}
      onKeyUp={(e) => release(e.key)}
      onBlur={() => { if (typeof held.current === "string") stop(); }}
    >
      {children}
    </button>
  );
}
