// The panels: cards that can be moved, resized, closed, enlarged and hidden.
// All of them stay in the page all the time and only change their rectangle,
// so a panel keeps its content, its cursor and its 3D view when it moves.
import { useEffect, useLayoutEffect, useRef, useState } from "react";
import { ArrowDown, ArrowLeft, ArrowRight, ArrowUp, ChevronDown, EyeOff, Maximize2, Minimize2, MoreHorizontal } from "lucide-react";
import { cn } from "cn";
import { Button } from "@/components/ui/button";
import { DropdownMenu, DropdownMenuContent, DropdownMenuItem, DropdownMenuSeparator, DropdownMenuTrigger } from "@/components/ui/dropdown-menu";
import { PANELS, arrange, stack, resize, put, placeAt, nudge, toggle, hide, enlarge } from "./layout.js";

const NARROW = 860;
const box = ({ x, y, w, h }) => ({ left: x, top: y, width: w, height: h });

function useSize(ref) {
  const [size, setSize] = useState({ width: 0, height: 0 });
  useLayoutEffect(() => {
    const read = () => setSize({ width: ref.current.clientWidth, height: ref.current.clientHeight });
    const watch = new ResizeObserver(read);
    watch.observe(ref.current);
    read();
    return () => watch.disconnect();
  }, []);
  return size;
}

/** `panels` gives each panel its {title, note, extra, body}. `children` is
 *  what lies over all panels. onDrag says which panel is on the move. */
export function Panels({ layout, setLayout, panels, children, onDrag }) {
  const outer = useRef(null), { width, height } = useSize(outer);
  const [drag, setDrag] = useState(null);     // {id, x, y, from, place}
  const [sizing, setSizing] = useState(false);
  const narrow = width < NARROW && !layout.full;
  // While a panel is moved, the others already make room for it.
  const next = drag?.place ? put(layout, drag.id, drag.place) : layout;
  const spots = narrow ? stack(layout, width) : arrange(next, width, height);
  // At first the panels are just there; only later changes are shown as movement.
  const [ready, setReady] = useState(false);
  useEffect(() => { if (width) setReady(true); }, [width > 0]);
  const still = sizing || !ready;

  const grab = (id) => (e) => {
    if (e.button || narrow || layout.full || e.target.closest("button")) return;
    const head = e.currentTarget, start = [e.clientX, e.clientY], from = spots.rects[id], origin = outer.current.getBoundingClientRect();
    let moving = false, place;
    const move = (e) => {
      const x = e.clientX - start[0], y = e.clientY - start[1];
      if (!moving && Math.hypot(x, y) < 5) return;
      if (!moving) moving = true, onDrag?.(id);
      place = placeAt(layout, id, width, height, e.clientX - origin.left, e.clientY - origin.top) ?? place;
      setDrag({ id, x, y, from, place });
    };
    const end = (e) => {
      for (const [name, f] of on) head.removeEventListener(name, f), removeEventListener(name, f);
      if (moving) onDrag?.(undefined);
      setDrag(null);
      if (moving && e.type === "pointerup" && place) setLayout(put(layout, id, place));
    };
    const key = (e) => { if (e.key === "Escape") end(e); };
    const on = [["pointermove", move], ["pointerup", end], ["pointercancel", end], ["keydown", key]];
    head.setPointerCapture(e.pointerId);
    for (const [name, f] of on) (name === "keydown" ? window : head).addEventListener(name, f);
  };

  return (
    <div ref={outer} className={cn("relative min-h-0 flex-1", narrow ? "overflow-x-hidden overflow-y-auto" : "overflow-visible")}>
      <div className="relative" style={{ height: narrow ? spots.height : height }}>
        {drag?.place && <div className="absolute rounded-3xl border-2 border-dashed border-foreground/15 bg-foreground/[0.03]" style={box(spots.rects[drag.id])} />}
        {PANELS.map((id) => {
          const rect = spots.rects[id], moved = drag?.id === id, p = panels[id];
          const at = moved ? { ...drag.from, x: drag.from.x + drag.x, y: drag.from.y + drag.y } : rect;
          const closed = layout.closed.includes(id) && layout.full !== id;
          return (
            <section key={id} id={`panel-${id}`} aria-label={p.title} hidden={!rect} data-closed={closed || undefined}
              className={cn("group/panel absolute flex flex-col overflow-hidden rounded-3xl bg-card text-card-foreground shadow-sm ring-1 ring-foreground/5 dark:ring-foreground/10",
                moved ? cn("shadow-xl", id === "program" || id === "tape" ? "z-[4]" : "z-[8]") : !still && "transition-[left,top,width,height] duration-200 ease-out motion-reduce:transition-none")}
              style={at && box(at)}>
              <header onPointerDown={grab(id)} onDoubleClick={(e) => { if (!e.target.closest("button")) setLayout(enlarge(layout, id)); }}
                className={cn("flex h-12 shrink-0 items-center gap-2 pr-2 pl-5 select-none", !narrow && !layout.full && (moved ? "cursor-grabbing" : "cursor-grab"))}>
                <h2 className="truncate text-sm font-medium">{p.title}</h2>
                <span className="min-w-0 flex-1 truncate text-sm text-muted-foreground tabular-nums">{p.note}</span>
                {!closed && p.extra}
                <PanelMenu {...{ id, layout, setLayout, narrow }} title={p.title} />
                <Button variant="ghost" size="icon-sm" className="text-muted-foreground aria-expanded:not-hover:bg-transparent" id={`toggle-${id}`} aria-expanded={!closed} aria-controls={`panel-${id}`}
                  aria-label={`${closed ? "Open" : "Close"} ${p.title}`} onClick={() => setLayout(layout.full === id ? enlarge(layout, id) : toggle(layout, id))}>
                  {layout.full === id ? <Minimize2 /> : <ChevronDown className={cn("transition-transform motion-reduce:transition-none", closed && "-rotate-90")} />}
                </Button>
              </header>
              <div className="min-h-0 flex-1" inert={closed}>{p.body}</div>
            </section>
          );
        })}
        {!drag && spots.bars.map((bar) => (
          <Bar key={bar.key} bar={bar} onSize={(by) => setLayout(resize(layout, bar, by, spots))}
            onStart={() => { setSizing(true); return (by) => setLayout(resize(layout, bar, by, spots)); }} onEnd={() => setSizing(false)} />
        ))}
        {children}
      </div>
    </div>
  );
}

/** The space between two panels. It can be dragged, or moved with the arrows. */
function Bar({ bar, onStart, onSize, onEnd }) {
  const upright = bar.left !== undefined;
  const down = (e) => {
    const el = e.currentTarget, start = upright ? e.clientX : e.clientY, size = onStart();
    el.setPointerCapture(e.pointerId);
    const move = (e) => size((upright ? e.clientX : e.clientY) - start);
    const end = () => {
      el.removeEventListener("pointermove", move);
      el.removeEventListener("pointerup", end);
      el.removeEventListener("pointercancel", end);
      onEnd();
    };
    el.addEventListener("pointermove", move);
    el.addEventListener("pointerup", end);
    el.addEventListener("pointercancel", end);
  };
  const key = (e) => {
    const by = { ArrowLeft: upright && -24, ArrowRight: upright && 24, ArrowUp: !upright && -24, ArrowDown: !upright && 24 }[e.key];
    if (!by) return;
    e.preventDefault();
    e.stopPropagation();
    onSize(by);
  };
  return (
    <div role="separator" tabIndex={0} aria-orientation={upright ? "vertical" : "horizontal"} aria-label="Resize the panels" style={box(bar)} onPointerDown={down} onKeyDown={key}
      className={cn("group/bar absolute z-[7] flex touch-none items-center justify-center outline-none", upright ? "cursor-col-resize" : "cursor-row-resize")}>
      <span className={cn("rounded-full bg-foreground/25 opacity-0 transition-opacity group-hover/bar:opacity-100 group-focus-visible/bar:bg-ring group-focus-visible/bar:opacity-100 group-active/bar:opacity-100", upright ? "h-10 w-1" : "h-1 w-10")} />
    </div>
  );
}

function PanelMenu({ id, title, layout, setLayout, narrow }) {
  const full = layout.full === id;
  const ways = [["left", "Move left", ArrowLeft], ["right", "Move right", ArrowRight], ["up", "Move up", ArrowUp], ["down", "Move down", ArrowDown]];
  return (
    <DropdownMenu>
      <DropdownMenuTrigger asChild>
        <Button variant="ghost" size="icon-sm" id={`menu-${id}`} aria-label={`${title}: move, enlarge or hide`}
          className="text-muted-foreground opacity-0 group-hover/panel:opacity-100 focus-visible:opacity-100 aria-expanded:opacity-100 pointer-coarse:opacity-100"><MoreHorizontal /></Button>
      </DropdownMenuTrigger>
      <DropdownMenuContent align="end">
        {!narrow && !full && <>
          {ways.map(([way, name, Icon]) => {
            const to = nudge(layout, id, way);
            return <DropdownMenuItem key={way} disabled={!to} onSelect={() => setLayout(to)}><Icon />{name}</DropdownMenuItem>;
          })}
          <DropdownMenuSeparator />
        </>}
        <DropdownMenuItem onSelect={() => setLayout(enlarge(layout, id))}>{full ? <Minimize2 /> : <Maximize2 />}{full ? "Back to all panels" : "Enlarge"}</DropdownMenuItem>
        <DropdownMenuItem onSelect={() => setLayout(hide(layout, id))}><EyeOff />Hide</DropdownMenuItem>
      </DropdownMenuContent>
    </DropdownMenu>
  );
}
