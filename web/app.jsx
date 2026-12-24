// The page: a bar at the top, the panels, and the play bar.
import { useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { CircleDot, LayoutGrid, Moon, Pause, Play, RotateCcw, Scan, SlidersHorizontal, StepBack, StepForward, Sun } from "lucide-react";
import { cn } from "cn";
import { Button } from "@/components/ui/button";
import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle } from "@/components/ui/dialog";
import { DropdownMenu, DropdownMenuCheckboxItem, DropdownMenuContent, DropdownMenuItem, DropdownMenuSeparator, DropdownMenuTrigger } from "@/components/ui/dropdown-menu";
import { Input } from "@/components/ui/input";
import { Label } from "@/components/ui/label";
import { Popover, PopoverContent, PopoverTrigger } from "@/components/ui/popover";
import { Select, SelectContent, SelectGroup, SelectItem, SelectTrigger, SelectValue } from "@/components/ui/select";
import { Slider } from "@/components/ui/slider";
import { Switch } from "@/components/ui/switch";
import { ToggleGroup, ToggleGroupItem } from "@/components/ui/toggle-group";
import { Tooltip, TooltipContent, TooltipProvider, TooltipTrigger } from "@/components/ui/tooltip";
import { colored } from "./colors.js";
import { FIRST, check, hide, open } from "./layout.js";
import { Panels } from "./panels.jsx";
import * as player from "./player.js";
import { groupOf, GROUPS, helpOf } from "./groups.js";
import { toHtml, tokensOf } from "./highlight.js";
import { label } from "./values.js";

const { useUi } = player;
const $ = (id) => document.getElementById(id);
const TITLES = { program: "Program", tape: "Tape", output: "Output", code: "Code", input: "Input", memory: "Stack and memory", map: "Map" };

/** Something that is remembered from one visit to the next. */
function useKept(name, first, valid = (x) => x) {
  const [value, setValue] = useState(() => {
    try { return valid(JSON.parse(localStorage.getItem(name))) ?? first; } catch { return first; }
  });
  const keep = (x) => {
    setValue(x);
    try { localStorage.setItem(name, JSON.stringify(x)); } catch { /* then only until the page is closed */ }
  };
  return [value, keep];
}

const short = (s, most) => [...s].length > most ? [...s].slice(0, most - 1).join("") + "\u2026" : s;

/** A round button with only an icon; its name shows when the mouse is on it. */
function IconButton({ name, keys, children, ...props }) {
  return (
    <Tooltip>
      <TooltipTrigger asChild><Button variant="ghost" size="icon" aria-label={name} {...props}>{children}</Button></TooltipTrigger>
      <TooltipContent>{name}{keys && <kbd className="ml-1.5 opacity-60">{keys}</kbd>}</TooltipContent>
    </Tooltip>
  );
}

// ----------------------------------------------------------------- the top

function TopBar({ layout, setLayout, titles, dark, setDark }) {
  const ui = useUi();
  return (
    <header className="flex h-10 shrink-0 items-center gap-1">
      <h1 className="mr-3 pl-2 text-base font-semibold tracking-tight">PPMP</h1>
      <Select value={ui.example} onValueChange={player.choose}>
        <SelectTrigger id="example" aria-label="Example" className="bg-card shadow-sm ring-1 ring-foreground/5 dark:bg-card dark:ring-foreground/10"><SelectValue placeholder="Example">{ui.example}</SelectValue></SelectTrigger>
        <SelectContent position="popper"><SelectGroup>
          {player.examples.map(({ name }) => <SelectItem key={name} value={name}>{name}</SelectItem>)}
        </SelectGroup></SelectContent>
      </Select>
      <div className="flex-1" />
      <DropdownMenu>
        <DropdownMenuTrigger asChild><Button id="panels" variant="ghost" size="icon" aria-label="Panels" title="Panels"><LayoutGrid /></Button></DropdownMenuTrigger>
        <DropdownMenuContent align="end">
          {titles.map(([id, title]) => (
            <DropdownMenuCheckboxItem key={id} checked={!layout.hidden.includes(id)} onSelect={(e) => e.preventDefault()}
              onCheckedChange={(on) => setLayout(on ? open(layout, id) : hide(layout, id))}>{title}</DropdownMenuCheckboxItem>
          ))}
          <DropdownMenuSeparator />
          <DropdownMenuItem onSelect={() => setLayout(FIRST)}><RotateCcw />Reset the panels</DropdownMenuItem>
        </DropdownMenuContent>
      </DropdownMenu>
      <Settings />
      <Button id="theme" variant="ghost" size="icon" aria-label={dark ? "Light mode" : "Dark mode"} title={dark ? "Light mode" : "Dark mode"} onClick={() => setDark(!dark)}>
        {dark ? <Sun /> : <Moon />}
      </Button>
    </header>
  );
}

function Settings() {
  const ui = useUi();
  const row = "flex items-center justify-between gap-6";
  return (
    <Popover>
      <PopoverTrigger asChild><Button id="settings" variant="ghost" size="icon" aria-label="Settings" title="Settings"><SlidersHorizontal /></Button></PopoverTrigger>
      <PopoverContent align="end" className="flex w-80 flex-col gap-5 p-5">
        <div className={row}>
          <span className="text-sm font-medium" id="labels-name">Show values</span>
          <ToggleGroup id="labels" type="single" size="sm" spacing={1} aria-labelledby="labels-name" value={ui.labels} onValueChange={(v) => v && player.setLabels(v)}>
            <ToggleGroupItem value="auto">Auto</ToggleGroupItem>
            <ToggleGroupItem value="number">123</ToggleGroupItem>
            <ToggleGroupItem value="text">Abc</ToggleGroupItem>
          </ToggleGroup>
        </div>
        <div className={row}><Label htmlFor="follow">Follow the program</Label><Switch id="follow" checked={ui.follow} onCheckedChange={player.setFollow} /></div>
        <div className={row}><Label htmlFor="calm">Reduce motion</Label><Switch id="calm" checked={ui.calm} onCheckedChange={player.setCalm} /></div>
        <div className={row}>
          <Label htmlFor="seed">Random seed</Label>
          <Input id="seed" inputMode="numeric" placeholder="any" autoComplete="off" className="w-28 text-right tabular-nums" aria-invalid={ui.seedBad} value={ui.seed} onChange={(e) => player.write({ seed: e.target.value })} />
        </div>
        {ui.seedBad && <p className="-mt-2 text-sm text-destructive">{ui.problem}</p>}
      </PopoverContent>
    </Popover>
  );
}

// -------------------------------------------------------------- the panels

const page = "h-full resize-none rounded-none border-0 bg-transparent px-5 pt-1 pb-5 font-mono leading-relaxed [field-sizing:fixed] focus-visible:ring-0 md:text-[13px]";

/** An editor: the field with the cursor lies over the same text in colours,
 *  and its own letters are not drawn. Both scroll together, as one. */
function Code({ shown }) {
  const ui = useUi();
  const tokens = useMemo(() => shown ? tokensOf(ui.source) : [], [shown, ui.source]);
  const marks = [], pc = ui.state && !ui.state.ended ? ui.state.pc : -1;
  if (shown && ui.loaded === ui.source) {
    for (const i of new Set([...ui.stops, pc])) {
      const op = ui.program.ops[i];
      if (op) marks.push([op.from, op.to, `${i === pc ? "here" : ""}${ui.stops.has(i) ? " stop" : ""}`.trim()]);
    }
  }
  const text = "m-0 min-h-full min-w-full px-5 pt-1 pb-5 font-mono text-[13px] leading-relaxed whitespace-pre";
  return (
    <div className="flex h-full flex-col">
      <div className="min-h-0 flex-1 overflow-auto">
        <div className="relative min-h-full w-max min-w-full">
          <pre id="colours" aria-hidden className={cn(text, "code")} dangerouslySetInnerHTML={{ __html: toHtml(tokens, marks) + "\n" }} />
          <textarea id="source" aria-label="Code" aria-describedby="problem" wrap="off" spellCheck={false} autoCapitalize="off" autoComplete="off"
            className={cn(text, "absolute inset-0 size-full resize-none overflow-hidden bg-transparent text-transparent caret-foreground outline-none selection:bg-blue-500/25 selection:text-transparent")}
            value={ui.source} onChange={(e) => player.write({ source: e.target.value })} />
        </div>
      </div>
      <p id="problem" role="alert" hidden={!ui.problem} className="px-5 pb-4 text-sm text-destructive">{ui.problem}</p>
    </div>
  );
}

function ProgramInput() {
  const ui = useUi();
  return (
    <div className="flex h-full flex-col">
      <textarea id="input" aria-label="Input" placeholder="What the program reads" spellCheck={false} autoCapitalize="off" autoComplete="off"
        className={cn(page, "min-h-0 w-full flex-1 outline-none placeholder:font-sans placeholder:text-muted-foreground")} value={ui.input} onChange={(e) => player.write({ input: e.target.value })} />
      <div className="flex items-center justify-between px-5 pb-4">
        <Label htmlFor="input-ends" className="font-normal text-muted-foreground">Nothing more after this</Label>
        <Switch id="input-ends" checked={ui.ends} onCheckedChange={(ends) => player.write({ ends })} />
      </div>
    </div>
  );
}

function Output() {
  const { output, cut } = useUi(), box = useRef(null), atEnd = useRef(true);
  const pieces = useMemo(() => colored(output), [output]);
  // It stays at the end, unless someone scrolled up to read.
  useLayoutEffect(() => { if (atEnd.current) box.current.scrollTop = box.current.scrollHeight; }, [output]);
  return (
    <div className="relative h-full">
      {!output && <p className="absolute px-5 pt-1 text-sm text-muted-foreground">Nothing yet</p>}
      <pre id="output" ref={box} tabIndex={0} aria-label="Output" onScroll={({ currentTarget: b }) => { atEnd.current = b.scrollTop + b.clientHeight >= b.scrollHeight - 8; }}
        className="h-full overflow-auto px-5 pt-1 pb-5 font-mono text-[13px] leading-relaxed outline-none">
        {/* As in a terminal, lines of up to 80 letters stay whole. */}
        <span className="block w-max max-w-[max(100%,80ch)] break-words whitespace-pre-wrap">
          {cut && <span className="text-muted-foreground">{"(only the end is kept)\n"}</span>}
          {pieces.map(([text, style], i) => style ? <span key={i} style={style}>{text}</span> : text)}
        </span>
      </pre>
    </div>
  );
}

function Memory() {
  const { state, labels } = useUi();
  if (!state) return null;
  const row = (name, value, where, here) => (
    <li key={name}>
      <button onClick={() => player.readValue(where)} title="Read it in full"
        className="flex w-full items-baseline justify-between gap-3 rounded-lg px-2 py-1 text-left outline-none hover:bg-muted focus-visible:ring-3 focus-visible:ring-ring/30">
        <span className={cn("text-xs text-muted-foreground tabular-nums", here && "font-semibold text-teal-600 dark:text-teal-400")}>{name}{here && " MP"}</span>
        <b className="truncate font-mono text-[13px] font-normal">{label(value, labels, 20)}</b>
      </button>
    </li>
  );
  const below = state.sp - state.stack.length, none = (s) => <li className="px-2 py-1 text-sm text-muted-foreground">{s}</li>;
  const list = "min-w-0 flex-1", title = "px-2 pb-1 text-xs font-medium text-muted-foreground";
  return (
    <div className="flex h-full gap-3 overflow-auto px-3 pt-1 pb-4">
      <div className={list}>
        <h3 className={title}>Stack</h3>
        <ol id="stack-list">
          {state.stack.map((v, i) => row(String(below + i + 1), v, { index: below + i })).reverse()}
          {!state.sp ? none("empty") : below > 0 && none(`${below.toLocaleString("en")} more below`)}
        </ol>
      </div>
      <div className={list}>
        <h3 className={title}>Cells that are not 0</h3>
        <ol id="cell-list">
          {state.cells.map(([i, v]) => { const at = String(BigInt(state.mp) + BigInt(i)); return row(at, v, { cell: at }, i === 0); })}
          {!state.cells.length && none("none")}
        </ol>
      </div>
    </div>
  );
}

/** What the map has. The key that the program used last is always in view. */
function MapList() {
  const { state, labels } = useUi(), used = useRef(null);
  const keys = state?.map ?? [], at = keys.findIndex(([, , how]) => how), name = at < 0 ? "" : JSON.stringify(keys[at][0]);
  useLayoutEffect(() => { used.current?.scrollIntoView({ block: "nearest" }); }, [name, at]);
  if (!keys.length) return <p className="px-5 pt-1 text-sm text-muted-foreground">No keys yet</p>;
  return (
    <ol id="map-list" className="h-full overflow-auto px-3 pb-4">
      {keys.map(([key, value, how], i) => (
        <li key={typeof key === "string" ? key : i} ref={how ? used : undefined}>
          <button onClick={() => player.readValue({ key: i })} title="Read the value in full"
            className="flex w-full items-baseline gap-3 rounded-lg px-2 py-1 text-left font-mono text-[13px] outline-none hover:bg-muted focus-visible:ring-3 focus-visible:ring-ring/30">
            <span className={cn("min-w-0 flex-1 truncate text-muted-foreground", how && "font-semibold text-orange-600 dark:text-orange-300")}>{label(key, labels, 24)}</span>
            <b className={cn("min-w-0 truncate font-normal", how === 2 && "font-semibold")}>{label(value, labels, 20)}</b>
          </button>
        </li>
      ))}
      {state.keys > keys.length && <li className="px-2 py-1 text-sm text-muted-foreground">{`${keys.length} of ${state.keys.toLocaleString("en")} keys`}</li>}
    </ol>
  );
}

/** A place for a 3D view. What the mouse is on is explained next to it. */
function View({ id, name, setTip, onPan, children }) {
  const down = useRef(null), last = useRef(0);
  const on = {
    onPointerDown(e) {
      down.current = [e.clientX, e.clientY];
      last.current = e.clientX;
      setTip(null);
      if (onPan) e.currentTarget.setPointerCapture(e.pointerId);
    },
    onPointerUp(e) {
      const from = down.current;
      down.current = null;
      if (!from || Math.hypot(e.clientX - from[0], e.clientY - from[1]) > 5) return;
      const hit = player.scene?.pick(e.clientX, e.clientY);
      if (hit) hit.op !== undefined ? player.toggleBreak(hit.op) : player.readValue(hit);
    },
    onPointerMove(e) {
      if (e.buttons && onPan && down.current) onPan(e.clientX - last.current), last.current = e.clientX;
      const hit = !e.buttons && e.pointerType !== "touch" && player.scene?.pick(e.clientX, e.clientY);
      e.currentTarget.style.cursor = hit ? "pointer" : onPan ? "grab" : "";
      setTip(hit ? { hit, x: e.clientX, y: e.clientY } : null);
    },
    onPointerLeave() { setTip(null); },
    onPointerCancel() { down.current = null; },
    onWheel: onPan && ((e) => { if (e.deltaX) onPan(-e.deltaX); }),
  };
  return (
    <div className="relative size-full">
      <div id={`view-${id}`} role="img" tabIndex={0} aria-label={name} {...on}
        className={cn("absolute inset-0 outline-none focus-visible:ring-3 focus-visible:ring-ring/30 focus-visible:ring-inset", onPan && "touch-pan-y")} />
      {children}
    </div>
  );
}

function Tip({ tip }) {
  const ui = useUi(), box = useRef(null);
  useLayoutEffect(() => {
    const el = box.current;
    if (!el || !tip) return;
    const { offsetWidth: w, offsetHeight: h } = el, below = tip.y + 18;
    el.style.left = `${Math.max(8, Math.min(tip.x + 14, innerWidth - w - 8))}px`;
    el.style.top = `${below + h > innerHeight - 8 ? tip.y - h - 14 : below}px`;
  });
  const op = tip?.hit.op !== undefined && ui.program.ops[tip.hit.op], kind = op && player.kinds[op.kind];
  return (
    <div id="tip" ref={box} hidden={!tip} className="pointer-events-none fixed z-40 max-w-72 rounded-2xl bg-popover px-3.5 py-2.5 text-sm text-popover-foreground shadow-lg ring-1 ring-foreground/5 dark:ring-foreground/10">
      {op ? <>
        <p className="flex items-center gap-2">
          <span className="size-2.5 shrink-0 rounded-full ring-1 ring-foreground/20" style={{ background: (op.text[0] === "'" ? GROUPS.flow : groupOf(kind)).color }} />
          <b className="truncate font-mono font-semibold">{short(op.text, 30)}</b><span>{helpOf(op, kind)}</span>
        </p>
        {kind.stack !== "-" && op.text[0] !== "'" && <p className="mt-1 font-mono text-xs text-muted-foreground">{kind.stack.replace("->", "\u2192")}</p>}
        <p className="mt-1 text-xs text-muted-foreground">{ui.stops.has(tip.hit.op) ? "Click to remove the breakpoint" : "Click to set a breakpoint"}</p>
      </> : tip && <>
        <p>{tip.hit.cell !== undefined && `Cell ${tip.hit.cell}: `}<b className="font-mono font-semibold">{label(tip.hit.value, ui.labels, 28)}</b></p>
        <p className="mt-1 text-xs text-muted-foreground">Click to read it in full</p>
      </>}
    </div>
  );
}

// ------------------------------------------------------------ the play bar

function Status({ codeOpen }) {
  const { state, program, message, playing, problem, failed } = useUi();
  const op = program?.ops[state?.pc], kind = op && player.kinds[op.kind];
  const wrong = failed || (!codeOpen && problem) || (state?.status === player.ERROR && message);
  return (
    // Screen readers hear about a step or a stop, not about a running program.
    <div id="status" aria-live={playing ? "off" : "polite"} className="min-w-0 pl-2 text-sm">
      {wrong ? <p className="text-destructive">{wrong}</p>
        : message ? <p>{message}</p>
        : state?.ended ? <p>The program has ended.</p>
        : kind && <p className="truncate"><b className="mr-2 font-mono font-semibold">{short(op.text ?? "", 24)}</b>{helpOf(op, kind)}</p>}
      {state && <p className="truncate text-xs text-muted-foreground tabular-nums">Step {state.step.toLocaleString("en")}{state.threads && `, thread ${state.thread.toLocaleString("en")} of ${state.threads.toLocaleString("en")}`}{state.depth > 0 && `, ${state.depth.toLocaleString("en")} waiting call${state.depth === 1 ? "" : "s"}`}</p>}
    </div>
  );
}

function PlayBar({ codeOpen }) {
  const ui = useUi(), able = player.can(ui);
  return (
    <footer className="relative grid shrink-0 grid-cols-[auto_minmax(0,1fr)] items-center gap-x-3 gap-y-3 md:gap-x-6 md:grid-cols-[minmax(0,1fr)_auto_minmax(0,1fr)]">
      <Ask shown={able.answer} />
      <div className="col-span-2 md:col-span-1"><Status codeOpen={codeOpen} /></div>
      <div className="flex items-center gap-1 justify-self-start rounded-full bg-card p-1.5 shadow-sm ring-1 ring-foreground/5 dark:ring-foreground/10">
        <IconButton id="restart" name="Restart" keys="Home" onClick={player.load}><RotateCcw /></IconButton>
        <IconButton id="back" name="Step back" keys={"\u2190"} disabled={!able.back} onClick={player.back}><StepBack /></IconButton>
        <Button id="play" className="w-24" disabled={!able.play} onClick={() => ui.playing ? player.pause() : player.play()}>
          {ui.playing ? <Pause className="fill-current" /> : <Play className="fill-current" />}{ui.playing ? "Pause" : "Play"}
        </Button>
        <IconButton id="step" name="Step" keys={"\u2192"} disabled={!able.step} onClick={player.step}><StepForward /></IconButton>
      </div>
      <div className="flex min-w-0 flex-col items-end justify-end gap-2 pr-2 md:flex-row md:items-center md:gap-3">
        <span id="speed-now" className="max-w-full truncate text-xs text-muted-foreground tabular-nums md:text-sm">{player.speedText(ui.speed)}</span>
        <Slider id="speed" className="max-w-24 md:w-32 md:max-w-none md:shrink-0" min={0} max={player.SPEEDS.length - 1} step={1} value={[ui.speed]} onValueChange={([i]) => player.setSpeed(i)}
          aria-label="Speed" />
      </div>
    </footer>
  );
}

/** Asks for a line when the program wants one that it was not given. */
function Ask({ shown }) {
  const [line, setLine] = useState(""), field = useRef(null);
  useEffect(() => {
    if (shown && !document.activeElement?.matches("textarea")) field.current.focus();
  }, [shown]);
  const send = (e) => {
    e.preventDefault();
    setLine("");
    player.give(line, false);
  };
  return (
    <form id="ask" hidden={!shown} onSubmit={send} className="absolute bottom-full left-1/2 z-20 mb-4 flex w-[min(30rem,100%)] -translate-x-1/2 gap-2 rounded-full bg-popover p-2 shadow-lg ring-1 ring-foreground/5 dark:ring-foreground/10">
      <Input id="more" ref={field} aria-label="Next line of input" placeholder="The program asks for a line" autoComplete="off" className="font-mono placeholder:font-sans" value={line} onChange={(e) => setLine(e.target.value)} />
      <Button type="button" id="no-more" variant="ghost" onClick={() => player.give(undefined, true)}>No more</Button>
      <Button type="submit">Send</Button>
    </form>
  );
}

function Value() {
  const { value } = useUi(), last = useRef(value);
  if (value) last.current = value;   // still there while it fades away
  const v = last.current, box = "max-h-[30vh] overflow-auto rounded-2xl bg-muted px-4 py-3 font-mono text-[13px] break-all whitespace-pre-wrap";
  return (
    <Dialog open={Boolean(value)} onOpenChange={(on) => { if (!on) player.closeValue(); }}>
      <DialogContent id="value" className="sm:max-w-xl">
        <DialogHeader>
          <DialogTitle id="value-title">{v?.title}</DialogTitle>
          <DialogDescription id="value-size">{v?.size}</DialogDescription>
        </DialogHeader>
        <pre id="value-number" tabIndex={0} aria-label="As a number" className={box}>{v?.number}</pre>
        <p className="text-sm text-muted-foreground">As text</p>
        <pre id="value-text" tabIndex={0} aria-label="As text" className={box}>{v?.text}</pre>
      </DialogContent>
    </Dialog>
  );
}

// ---------------------------------------------------------------- the page

/** Space plays, the arrows step, and Home starts again. */
function useKeys() {
  useEffect(() => {
    const press = (e) => {
      if (e.defaultPrevented || e.metaKey || e.ctrlKey || e.altKey || e.shiftKey) return;
      if (e.target.closest("textarea, input, pre, [role=combobox], [role=listbox], [role=menu], [role=dialog], [role=separator], [role=radiogroup], [role=switch]")) return;
      // A button uses the space itself, and a slider the other keys.
      if (e.target.closest(e.key === " " ? "button" : "[role=slider]")) return;
      const f = { " ": () => $("play").click(), ArrowRight: player.step, ArrowLeft: player.back, Home: player.load }[e.key];
      if (!f) return;
      e.preventDefault();
      f();
    };
    addEventListener("keydown", press);
    return () => removeEventListener("keydown", press);
  }, []);
}

/** The middle of a panel, or the bottom of the window if it is hidden. */
function placeOf(id) {
  const r = $("panel-" + id).getBoundingClientRect();
  return r.width ? { x: r.left + r.width / 2, y: r.top + Math.min(90, r.height / 2) } : { x: innerWidth / 2, y: innerHeight };
}

export function App() {
  const ui = useUi();
  const [kept, keep] = useKept("ppmp.layout", FIRST, (x) => x ? check(x) : undefined);
  const [dark, setDark] = useState(() => document.documentElement.classList.contains("dark"));
  const [tip, setTip] = useState(null), canvas = useRef(null);
  const theme = useRef(dark);
  theme.current = dark;
  useKeys();

  useEffect(() => {
    player.start({
      canvas: canvas.current, placeOf, theme: () => theme.current ? "dark" : "light",
      places: { program: $("view-program"), tape: $("view-tape") },
    });
    // The system's theme counts until one is chosen here.
    const system = matchMedia("(prefers-color-scheme: dark)");
    system.onchange = () => { try { if (localStorage.getItem("ppmp.theme")) return; } catch { /* nothing is chosen */ } setDark(system.matches); };
  }, []);
  useLayoutEffect(() => {
    document.documentElement.classList.toggle("dark", dark);
    player.scene?.setTheme(dark ? "dark" : "light");
  }, [dark]);
  const chooseTheme = (on) => {
    setDark(on);
    try { localStorage.setItem("ppmp.theme", on ? "dark" : "light"); } catch { /* then only until the page is closed */ }
  };

  // The map has a panel only if the program has a map.
  const hasMap = useMemo(() => ui.program?.ops?.some((op) => groupOf(player.kinds[op.kind]) === GROUPS.map), [ui.program]);
  const quiet = !hasMap && !kept.hidden.includes("map"), layout = quiet ? hide(kept, "map") : kept;
  const setLayout = (x) => keep(quiet ? { ...x, hidden: x.hidden.filter((id) => id !== "map") } : x);
  const titles = Object.entries(TITLES).filter(([id]) => hasMap || id !== "map");

  const shown = (id) => !layout.hidden.includes(id) && !layout.closed.includes(id) && (!layout.full || layout.full === id);
  const pan = (by) => { if (player.scene) player.scene.tape.pan(by), player.scene.dirty = true; };
  const panels = {
    program: {
      extra: (ui.moved || ui.follow) && <Button id="overview" variant="secondary" size="sm" onClick={() => player.setFollow(false)}><Scan />Show everything</Button>,
      body: <View id="program" setTip={setTip} name="The program as a keyboard in 3D, and its stack as a tower. The line at the bottom of the page describes each step in words." />,
    },
    tape: {
      note: ui.state && `MP ${ui.state.mp}`,
      body: <View id="tape" setTip={setTip} onPan={pan} name="The memory as a tape in 3D. The panel Stack and memory has it as text." />,
    },
    output: { body: <Output /> },
    code: {
      extra: <IconButton id="break-here" name="Breakpoint at the cursor" size="icon-sm" className="text-muted-foreground" onClick={() => player.breakAt($("source").selectionStart)}><CircleDot /></IconButton>,
      body: <Code shown={shown("code")} />,
    },
    input: { body: <ProgramInput /> },
    memory: { body: shown("memory") && <Memory /> },
    map: { note: ui.state?.keys > 0 && `${ui.state.keys.toLocaleString("en")} key${ui.state.keys === 1 ? "" : "s"}`, body: shown("map") && <MapList /> },
  };
  for (const [id, title] of Object.entries(TITLES)) panels[id].title = title;

  return (
    <TooltipProvider delayDuration={400}>
      <main className="flex h-dvh flex-col gap-4 overflow-hidden p-4">
        <TopBar {...{ layout, setLayout, titles, dark }} setDark={chooseTheme} />
        <Panels {...{ layout, setLayout, panels }} onDrag={(id) => { if (player.scene) player.scene.front = id; }}>
          <canvas id="scene" ref={canvas} aria-hidden className="pointer-events-none absolute inset-0 z-[5] size-full" />
        </Panels>
        <PlayBar codeOpen={shown("code")} />
      </main>
      <Tip tip={tip} />
      <Value />
    </TooltipProvider>
  );
}
