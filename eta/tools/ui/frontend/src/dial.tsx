/**
 * The dial: a knob to turn, beside a box holding the same number to type
 * into. Used from Eta as ui:dial (std/ui.eta), which documents the props and
 * checks every value again.
 *
 * Turning the knob, the wheel (once the knob has been clicked) and the arrow
 * keys move by `step`. The value is sent when the knob is let go (or the keys
 * pause); with `live` it is also sent while turning, at most every
 * DIAL_LIVE_MS. A typed number must be in range, whole when `whole` is set
 * and a multiple of `step` when `strict` is set; otherwise the box says what
 * is allowed and nothing is sent. The lit ticks shade from the accent at the
 * lowest value to the highlight (pink) at the highest.
 */

import { For, createEffect, createSignal, on, onCleanup, onMount, untrack } from 'solid-js';
import type { UiNode } from './model';
import { emitHandler, isHandler, str } from './model';
import { allowed, clean, problem, scaleOf, show, toPos, toValue } from './dialScale';
import { throttle } from './util';

type NodeProps = { node: UiNode };

/** Degrees from the lowest value to the highest. */
const SWEEP = 270;
const TICKS = 11;
/** Keys and the wheel send once they have paused this long. */
export const DIAL_KEY_PAUSE_MS = 350;
/** With 'live, values are sent while turning at most this often. */
export const DIAL_LIVE_MS = 100;

const angleOf = (pos: number) => -SWEEP / 2 + SWEEP * pos;

let dialSeq = 0;

export function Dial(props: NodeProps) {
  const id = `eta-dial-${++dialSeq}`;
  const scale = () => scaleOf(props.node.p);
  const server = () => {
    const v = props.node.p.value;
    return typeof v === 'number' && Number.isFinite(v) ? v : scale().min;
  };

  const [value, setValue] = createSignal(server());
  const [text, setText] = createSignal(show(server()));
  const [wrong, setWrong] = createSignal('');
  const [turning, setTurning] = createSignal(false);
  let box!: HTMLInputElement;
  let knob!: SVGGElement;
  let face!: SVGSVGElement;
  let keyTimer: ReturnType<typeof setTimeout> | undefined;
  let sent: number | undefined; // the last value sent, so the same one is not sent twice
  let grip: { last: number; pos: number } | null = null;

  const send = (v: number) => {
    if (v === server() || v === sent) return;
    sent = v;
    const h = props.node.p['on-change'];
    if (isHandler(h)) emitHandler(h, { value: v });
  };
  const live = throttle((v: number) => send(v), DIAL_LIVE_MS);
  const commit = () => {
    clearTimeout(keyTimer);
    keyTimer = undefined;
    live.cancel();
    send(value());
  };
  const later = () => {
    clearTimeout(keyTimer);
    keyTimer = setTimeout(commit, DIAL_KEY_PAUSE_MS);
  };
  const move = (v: number) => {
    const next = clean(v, scale());
    setValue(next);
    if (document.activeElement !== box) {
      setText(show(next));
      setWrong('');
    }
    if (props.node.p.live === true) live(next);
  };

  // Follow the value from Eta, unless one of ours is still on its way, and
  // never replace what someone is typing. Runs only when Eta's value changes.
  createEffect(
    on(server, (v) => {
      sent = undefined;
      if (untrack(turning) || keyTimer) return;
      setValue(v);
      if (document.activeElement !== box) {
        setText(show(v));
        setWrong('');
      }
    }),
  );

  // Turning: the knob follows the pointer's angle about the centre, from
  // wherever it was taken hold of, so taking hold never makes it jump.
  const pointerAngle = (ev: PointerEvent) => {
    const r = face.getBoundingClientRect();
    return (Math.atan2(ev.clientX - (r.left + r.width / 2), r.top + r.height / 2 - ev.clientY) * 180) / Math.PI;
  };
  const onPointerDown = (ev: PointerEvent) => {
    if (ev.button !== 0) return;
    ev.preventDefault();
    knob.focus();
    knob.setPointerCapture?.(ev.pointerId);
    grip = { last: pointerAngle(ev), pos: toPos(value(), scale()) };
    setTurning(true);
  };
  const onPointerMove = (ev: PointerEvent) => {
    if (!grip) return;
    const a = pointerAngle(ev);
    let d = a - grip.last;
    if (d > 180) d -= 360;
    if (d < -180) d += 360;
    grip.last = a;
    grip.pos = Math.min(1, Math.max(0, grip.pos + d / SWEEP));
    move(toValue(grip.pos, scale()));
  };
  const release = () => {
    if (!grip) return;
    grip = null;
    setTurning(false);
    commit();
  };

  const onKeyDown = (ev: KeyboardEvent) => {
    const s = scale();
    const by = ({ ArrowUp: 1, ArrowRight: 1, ArrowDown: -1, ArrowLeft: -1, PageUp: 10, PageDown: -10 } as Record<string, number>)[ev.key];
    if (by !== undefined) move(value() + by * s.step);
    else if (ev.key === 'Home') move(s.min);
    else if (ev.key === 'End') move(s.max);
    else return;
    ev.preventDefault();
    later();
  };

  // The wheel turns it only once it has been clicked, so scrolling the page
  // over a dial never changes a number.
  onMount(() => {
    const onWheel = (ev: WheelEvent) => {
      if (document.activeElement !== knob) return;
      ev.preventDefault();
      move(value() + (ev.deltaY < 0 ? scale().step : -scale().step));
      later();
    };
    knob.addEventListener('wheel', onWheel, { passive: false });
    onCleanup(() => knob.removeEventListener('wheel', onWheel));
  });
  onCleanup(() => {
    clearTimeout(keyTimer);
    live.cancel();
  });

  const typed = () => {
    const t = text().trim();
    const w = problem(t, scale());
    setWrong(w);
    if (w) return false;
    setValue(Number(t));
    commit();
    return true;
  };
  const onBoxKey = (ev: KeyboardEvent) => {
    if (ev.key === 'Enter') {
      if (typed()) box.blur();
    } else if (ev.key === 'Escape') {
      setText(show(value()));
      setWrong('');
      box.blur();
    }
  };
  const onBoxBlur = () => {
    if (typed()) setText(show(value()));
  };

  const pos = () => toPos(value(), scale());
  const label = () => str(props.node.p.label);
  const note = () => wrong() || str(props.node.p.hint, '');

  return (
    <div class="field dial" classList={{ turning: turning() }}>
      <svg ref={face} viewBox="0 0 72 72" class="dial-face">
        <For each={Array.from({ length: TICKS }, (_, i) => i)}>
          {(i) => (
            <line
              x1="36"
              y1="2"
              x2="36"
              y2="6.5"
              class="dial-tick"
              classList={{ on: i / (TICKS - 1) <= pos() + 1e-9 }}
              transform={`rotate(${angleOf(i / (TICKS - 1))} 36 36)`}
              style={{ '--mix': `${Math.round((100 * i) / (TICKS - 1))}%` }}
            />
          )}
        </For>
        <g
          ref={knob}
          class="dial-knob"
          tabindex="0"
          role="slider"
          aria-label={label()}
          aria-valuemin={scale().min}
          aria-valuemax={scale().max}
          aria-valuenow={value()}
          data-testid="dial-knob"
          onPointerDown={onPointerDown}
          onPointerMove={onPointerMove}
          onPointerUp={release}
          onPointerCancel={release}
          onKeyDown={onKeyDown}
        >
          <circle cx="36" cy="36" r="26" class="dial-cap" />
          <line x1="36" y1="13.5" x2="36" y2="23" class="dial-pointer" transform={`rotate(${angleOf(pos())} 36 36)`} />
        </g>
      </svg>
      <div class="dial-side">
        <label for={id} class="field-label">
          {label()}
        </label>
        <input
          ref={box}
          id={id}
          type="text"
          inputmode="decimal"
          autocomplete="off"
          class="dial-box"
          classList={{ bad: wrong() !== '' }}
          aria-invalid={wrong() !== ''}
          aria-describedby={`${id}-note`}
          title={allowed(scale())}
          value={text()}
          onInput={(ev) => setText(ev.currentTarget.value)}
          onFocus={() => box.select()}
          onKeyDown={onBoxKey}
          onBlur={onBoxBlur}
        />
        <div id={`${id}-note`} class="dial-note" classList={{ bad: wrong() !== '' }}>
          {note()}
        </div>
      </div>
    </div>
  );
}
