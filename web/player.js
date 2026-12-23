// Runs programs: it asks the worker for states and shows them in the scene.
// What the page shows is in `ui`, and the page reads it through `useUi`.
import { useSyncExternalStore } from "react";
import { Scene } from "./scene.js";
import { fromHex, label, visible } from "./values.js";

const data = JSON.parse(document.getElementById("data").textContent);
export const examples = data.examples;
export const OWN = "Your own";

export const MORE = 0, END = 1, ERROR = 2, WAIT = 3, BREAK = 4, STOPPED = 5;
const FASTEST = Infinity;
export const SPEEDS = [0.5, 1, 2, 4, 8, 15, 30, 60, 250, 1000, 10000, 100000, 1000000, FASTEST];
const ANIMATED = 30; // up to this many steps a second, every step is shown
export const KEPT = 16384;  // bytes of output the interpreter keeps

// ----------------------------------------------------------- what is shown

let ui = {
  example: "", source: "", input: "", ends: false, seed: "0", // what the user wrote
  speed: 1, labels: "auto", follow: false, calm: false, moved: false,
  problem: "", seedBad: false, message: "", failed: "",
  program: undefined, loaded: undefined, state: undefined, output: "", cut: false,
  playing: false, stops: new Set(), value: undefined,
};
const readers = new Set();

function set(more) {
  ui = { ...ui, ...more };
  for (const f of readers) f();
}
const subscribe = (f) => (readers.add(f), () => readers.delete(f));
export const useUi = () => useSyncExternalStore(subscribe, () => ui);
export let kinds, scene;

// ------------------------------------------------------------------ worker

const waiting = new Map();
let worker, asked = 0;

function startWorker() {
  worker = new Worker(URL.createObjectURL(new Blob([data.worker], { type: "text/javascript" })));
  worker.onmessage = ({ data: { id, answer, error } }) => {
    const { yes, no } = waiting.get(id);
    waiting.delete(id);
    error === undefined ? yes(answer) : no(new Error(error));
  };
  worker.onerror = (e) => {
    for (const { no } of waiting.values()) no(new Error(e.message || "the worker failed"));
    waiting.clear();
  };
  const wasm = Uint8Array.from(atob(data.wasm), (c) => c.charCodeAt(0));
  return ask("start", { wasm });
}

function ask(what, more = {}) {
  return new Promise((yes, no) => {
    waiting.set(++asked, { yes, no });
    worker.postMessage({ id: asked, ask: what, ...more });
  });
}

// ------------------------------------------------------------------- state

let loaded = "";            // the source that is loaded
let pending;                // a reload after an edit

// Everything that asks for a new state goes through here, one at a time.
let queue = Promise.resolve();
const alone = (work) => (queue = queue.then(work).catch(crashed));

async function crashed(e) {
  console.error(e);
  worker.terminate();
  waiting.clear();
  await startWorker();
  loaded = undefined;
  set({ playing: false, message: `The interpreter stopped: ${e.message}. Restart to run the program again.` });
}

const text = new TextDecoder();
export const place = (op) => `line ${op.line}, column ${op.col}`;

/** What the buttons can do now. */
export function can({ state, playing }) {
  const over = !state || state.ended || state.status === ERROR;
  return {
    play: playing || !over || loaded === undefined,
    step: !over && state.status !== WAIT,
    back: Boolean(state?.step),
    answer: state?.status === WAIT && !playing,
  };
}

/** Takes a new state from the worker, and shows it at once or with movement. */
async function present(next, ms = 0) {
  if (ms) await scene.play(next, ms);
  else scene.finish(), scene.show(next);
  set(next.output ? { state: next, output: text.decode(next.output), cut: next.output.length === KEPT } : { state: next });
}

/** Why a run stopped, or undefined if it goes on. */
function reason(next) {
  const op = ui.program.ops[next.pc];
  if (next.status === ERROR) return `Error at ${place(op)}: ${next.error}.`;
  if (next.status === BREAK) return `Breakpoint at ${place(op)}.`;
  if (next.status === STOPPED) return "This step was stopped because it takes long. Play or step again to give it four times as long.";
  if (next.status === WAIT) return "Waiting for input.";
  if (next.status === END || next.ended) return "";
  return undefined;
}

// ----------------------------------------------------------------- loading

const inputText = () => ui.input && !ui.input.endsWith("\n") ? ui.input + "\n" : ui.input;

/** Without a seed, each start gets a random one. */
function seed() {
  const s = ui.seed.trim();
  if (!s) return crypto.getRandomValues(new BigUint64Array(1))[0];
  return /^\d{1,20}$/.test(s) && BigInt(s) < 1n << 64n ? BigInt(s) : undefined;
}

/** Compiles the source and goes to its start. */
export function load() {
  clearTimeout(pending);
  pending = undefined;
  set({ playing: false });
  scene.finish();
  return alone(async () => {
    const { source, ends, program: old } = ui, start = seed();
    set({ seedBad: start === undefined });
    if (start === undefined) return set({ problem: "The seed must be a whole number from 0 to 18446744073709551615, or empty for a random one." });
    const { program, state } = await ask("load", { source, input: inputText(), seed: start, ended: ends });
    if (program.error) {
      // The version that ran before is gone from the interpreter only if this one loaded.
      return set({ problem: `Line ${program.line}, column ${program.col}: ${program.error}. The view still shows the last version that worked.` });
    }
    if (source !== loaded) {
      // The worker counts in bytes, and the editor in characters.
      const bytes = new TextEncoder().encode(source), plain = bytes.length === source.length;
      const chars = (n) => plain ? n : text.decode(bytes.subarray(0, n)).length;
      for (const op of program.ops) op.from = chars(op.start), op.to = chars(op.start + op.len);
    }
    if (source === loaded) {
      scene.forget();
      scene.room = 3.4;
      if (!scene.moved && !scene.follow) scene.overview();
    } else {
      // A breakpoint stays if there is still an operation in its place.
      const places = new Set([...ui.stops].map((i) => old.ops[i]).map((op) => `${op.line}:${op.col}`));
      set({ program, stops: new Set(program.ops.flatMap((op, i) => places.has(`${op.line}:${op.col}`) ? [i] : [])), moved: false });
      scene.setProgram(program, source);
      scene.setBreaks(ui.stops);
      scene.overview();
    }
    if (scene.follow) scene.setFollow(true);
    loaded = source;
    set({ loaded });
    await ask("breaks", { ops: [...ui.stops], count: ui.program.ops.length });
    if (!ui.program.ops.length) state.ended = true;
    await present(state);
    set({ problem: "", message: "" });
  });
}

function loadSoon() {
  clearTimeout(pending);
  pending = setTimeout(load, 350);
}

/** Loads an edit that has not been loaded yet. Returns whether it can run. */
async function ready() {
  if (pending !== undefined || loaded === undefined) await load();
  return ui.program && !ui.problem && loaded === ui.source;
}

/** Something was written in one of the fields: {source}, {input}, ... */
export function write(more) {
  set("source" in more ? { ...more, example: OWN } : more);
  loadSoon();
}

export function choose(name) {
  const e = examples.find((x) => x.name === name);
  if (!e) return;
  set({ example: name, source: e.source, input: e.input, ends: e.ends, seed: e.seed, stops: new Set() });
  return load();
}

// ----------------------------------------------------------------- running

const nextFrame = () => new Promise(requestAnimationFrame);
const speed = () => SPEEDS[ui.speed];
const until = (time) => new Promise((done) => setTimeout(done, Math.max(0, time - performance.now())));
let wake = () => {};

/** How long the movement of one step takes. */
const movement = () => ui.calm ? 0 : Math.min(1100, 920 / speed());

export async function play() {
  if (ui.playing || !await ready() || ui.state.ended) return;
  set({ playing: true, message: "" });
  await alone(async () => {
    let resume = true, why, owed = 0, last = performance.now();
    while (ui.playing) {
      const start = performance.now(), rate = speed();
      let next;
      if (rate <= ANIMATED) {
        next = await ask("go", { steps: 1, resume });
        if (next.step !== ui.state.step || next.status !== MORE) await present(next, next.step === ui.state.step ? 0 : movement());
        owed = 0;
      } else if (rate === FASTEST) {
        next = await ask("goFor", { ms: 12, resume });
        await present(next);
        await nextFrame();
      } else {
        // Steps are owed for the time since the last frame.
        owed = Math.min(owed + (start - last) * rate / 1000, rate / 4);
        const steps = Math.floor(owed);
        if (steps) {
          owed -= steps;
          next = await ask("go", { steps, resume });
          await present(next);
        }
        await nextFrame();
      }
      last = start;
      if (!next) continue;
      resume = false;
      why = reason(next);
      if (why !== undefined) break;
      if (rate <= ANIMATED && ui.playing) await Promise.race([until(start + 1000 / rate), new Promise((done) => { wake = done; })]);
    }
    set({ playing: false, message: why ?? "" });
  });
}

export function pause() {
  set({ playing: false });
  wake();
}

/** Ends a run, and waits until it has. */
function halt() {
  pause();
  scene.finish();
  return queue;
}

export async function step() {
  await halt();
  if (!await ready() || !can(ui).step) return;
  return alone(async () => {
    const next = await ask("go", { steps: 1, resume: true });
    set({ message: "" });
    await present(next, ui.calm || next.step === ui.state.step ? 0 : 750);
    // A breakpoint on the next operation is no reason to stop a single step.
    set({ message: next.status === BREAK ? "" : reason(next) ?? "" });
  });
}

export async function back() {
  await halt();
  if (!ui.state?.step) return;
  return alone(async () => {
    await present(await ask("back", { steps: 1 }));
    set({ message: "" });
  });
}

/** Gives a line to a program that waits for input, or ends the input. */
export async function give(line, ends) {
  if (line !== undefined) set({ input: inputText() + line + "\n" });
  if (ends) set({ ends: true });
  await halt();
  await alone(() => ask("input", { text: line === undefined ? "" : line + "\n", ended: Boolean(ends) }));
  set({ state: { ...ui.state, status: MORE }, message: "" });
  play();
}

export async function toggleBreak(i) {
  const stops = new Set(ui.stops), op = ui.program.ops[i];
  stops.has(i) ? stops.delete(i) : stops.add(i);
  scene.setBreaks(stops);
  set({ stops, message: `Breakpoint ${stops.has(i) ? "set" : "removed"} at ${place(op)}.` });
  await ask("breaks", { ops: [...stops], count: ui.program.ops.length });
}

/** A breakpoint on the last operation that starts at the cursor or before it. */
export async function breakAt(cursor) {
  if (!await ready()) return;
  const before = ui.source.slice(0, cursor).split("\n"), line = before.length, col = [...before.at(-1)].length + 1;
  const i = ui.program.ops.findLastIndex((op) => op.line === line && op.col <= col);
  if (i >= 0) return toggleBreak(i);
  set({ message: "There is no operation at the cursor." });
}

// ---------------------------------------------------------- reading a value

/** Reads a value in full, to show in a dialog: {index} or {cell}. */
export async function readValue({ index, cell, key }) {
  await halt();
  const { state } = ui, where = key !== undefined ? "map" : cell !== undefined ? "cell" : "stack";
  const i = where === "map" ? BigInt(key) : where === "cell" ? BigInt(cell) - BigInt(state.mp) : BigInt(state.sp - 1 - index);
  const v = await ask("full", { where, i });
  const n = v.digits && v.digits.length - (v.neg ? 1 : 0), bytes = fromHex(v.text);
  set({ value: {
    title: where === "map" ? `Map, key ${label(state.map[key][0], ui.labels, 28)}` : where === "cell" ? `Cell ${cell}` : i === 0n ? "Top of the stack" : `Stack, ${i} below the top`,
    size: n ? `As a number, ${n.toLocaleString("en")} digit${n === 1 ? "" : "s"}` : "As a number",
    number: v.digits ?? `${v.neg ? "-" : ""}about 2^${v.bits - 1}, which is too long to write out`,
    text: v.neg ? "A negative number is not text." : !v.bytes ? "Empty text." :
      visible(bytes).replaceAll("\\n", "\\n\n") + (v.bytes > bytes.length ? "\u2026" : "") + `\n(${v.bytes.toLocaleString("en")} byte${v.bytes === 1 ? "" : "s"})`,
  } });
}
export const closeValue = () => set({ value: undefined });

// ---------------------------------------------------------------- settings

export function setSpeed(i) {
  set({ speed: i });
  if (speed() > 1) wake();
}
export const speedText = (i) => SPEEDS[i] === FASTEST ? "as fast as it can" : `${SPEEDS[i].toLocaleString("en")} step${SPEEDS[i] === 1 ? "" : "s"}/s`;

export function setLabels(labels) {
  set({ labels });
  scene.setMode(labels);
}
export function setFollow(follow) {
  set({ follow, moved: false });
  scene.setFollow(follow);
}
export function setCalm(calm) {
  set({ calm });
  scene.calm = calm;
}

// ------------------------------------------------------------------- setup

/** Resolves when nothing is running or about to. For tests. */
async function idle() {
  for (let last; last !== queue;) {
    last = queue;
    await last;
    await new Promise((done) => setTimeout(done, 5));
  }
}

/** Starts the interpreter and draws in these elements of the page. */
export async function start({ canvas, places, placeOf, theme }) {
  try {
    kinds = await startWorker();
    scene = new Scene(canvas, places, kinds, placeOf);
  } catch (e) {
    console.error(e);
    return set({ failed: `The visualizer cannot start in this browser: ${e.message}. It needs WebAssembly and WebGL 2.` });
  }
  scene.setTheme(theme());
  scene.onMoved = () => { if (!ui.moved) set({ moved: true }); };
  const still = matchMedia("(prefers-reduced-motion: reduce)");
  still.onchange = () => setCalm(still.matches);
  setCalm(still.matches);
  // For tests and for looking around in the console.
  window.ppmp = { scene, ask, idle, get state() { return ui.state; }, get playing() { return ui.playing; }, get ui() { return ui; } };
  const frame = (now) => {
    scene.frame(now);
    requestAnimationFrame(frame);
  };
  requestAnimationFrame(frame);
  await choose("fibonacci");
}
