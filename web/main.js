// The page: it asks the worker for states and shows them in the scene.
import { Scene } from "./scene.js";
import { fromHex, label, visible } from "./values.js";

const $ = (id) => document.getElementById(id);
const data = JSON.parse($("data").textContent);

const MORE = 0, END = 1, ERROR = 2, WAIT = 3, BREAK = 4, STOPPED = 5;
const FASTEST = Infinity;
const SPEEDS = [0.5, 1, 2, 4, 8, 15, 30, 60, 250, 1000, 10000, 100000, 1000000, FASTEST];
const ANIMATED = 30; // up to this many steps a second, every step is shown
const KEPT = 16384;  // bytes of output the interpreter keeps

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

let kinds, scene, program, state;
let loaded = "";            // the source that is loaded
let stops = new Set();      // operations with a breakpoint
let playing = false;
let message = "";           // why it stopped
let pending;                // a reload after an edit

// Everything that asks for a new state goes through here, one at a time.
let queue = Promise.resolve();
const alone = (work) => (queue = queue.then(work).catch(crashed));

async function crashed(e) {
  console.error(e);
  playing = false;
  worker.terminate();
  waiting.clear();
  await startWorker();
  message = `The interpreter stopped: ${e.message}. Restart to run the program again.`;
  loaded = undefined;
  refresh();
}

const text = new TextDecoder();

function showOutput(bytes) {
  const box = $("output"), end = box.scrollTop + box.clientHeight >= box.scrollHeight - 8;
  box.textContent = "";
  if (bytes.length === KEPT) {
    const cut = document.createElement("span");
    cut.className = "cut";
    cut.textContent = "(only the end is kept)\n";
    box.append(cut);
  }
  box.append(text.decode(bytes));
  if (end) box.scrollTop = box.scrollHeight;
}

function place(op) { return `line ${op.line}, column ${op.col}`; }

function refresh() {
  const status = $("status");
  status.textContent = "";
  const bold = (s) => Object.assign(document.createElement("b"), { textContent: s });
  if (state && program) {
    const op = program.ops[state.pc];
    status.append(`Step ${state.step.toLocaleString("en")}. `);
    if (state.ended) status.append("The program has ended.");
    else if (op) {
      status.append("Next: ", bold(label3(op.text ?? "", 24)), ` at ${place(op)}. ${kinds[op.kind].help}. `, bold(kinds[op.kind].stack === "-" ? "" : kinds[op.kind].stack));
    }
    status.append(document.createElement("br"), `Stack ${state.sp.toLocaleString("en")}, MP ${state.mp}, waiting calls ${state.depth.toLocaleString("en")}. `);
  }
  if (message) {
    const note = document.createElement("span");
    note.className = state?.status === ERROR ? "problem" : "";
    note.append(bold(message));
    status.append(note);
  }
  // Screen readers hear about a step or a stop, not about a running program.
  status.setAttribute("aria-live", playing ? "off" : "polite");

  const over = !state || state.ended || state.status === ERROR;
  $("play").classList.toggle("playing", playing);
  $("play").lastElementChild.textContent = playing ? "Pause" : "Play";
  $("play").disabled = !playing && over && loaded !== undefined;
  $("step").disabled = over || state.status === WAIT;
  $("back").disabled = !state?.step;
  const asks = state?.status === WAIT && !playing;
  if (asks === $("ask").hidden) {
    $("ask").hidden = !asks;
    if (asks && document.activeElement !== $("source") && document.activeElement !== $("input")) $("more").focus();
  }
  listState();
}

const label3 = (s, most) => [...s].length > most ? [...s].slice(0, most - 1).join("") + "\u2026" : s;

function listState() {
  if (!$("as-text").open || !state) return;
  const mode = $("labels").value;
  const row = (name, value, where) => {
    const li = document.createElement("li"), b = document.createElement("button");
    b.textContent = label(value, mode, 20);
    b.title = "Read it in full";
    b.onclick = () => readValue(where);
    li.append(name, b);
    return li;
  };
  const none = (s) => Object.assign(document.createElement("li"), { textContent: s, className: "none" });
  const top = state.stack.map((v, i) => row(String(state.sp - state.stack.length + i + 1), v, { index: state.sp - state.stack.length + i })).reverse();
  if (state.sp > state.stack.length) top.push(none(`${(state.sp - state.stack.length).toLocaleString("en")} more below`));
  $("stack-list").replaceChildren(...top.length ? top : [none("empty")]);
  const cells = state.cells.map(([i, v]) => {
    const at = BigInt(state.mp) + BigInt(i);
    return row(`${at}${i === 0 ? " (MP)" : ""}`, v, { cell: String(at) });
  });
  $("cell-list").replaceChildren(...cells.length ? cells : [none("none")]);
}

/** Takes a new state from the worker, and shows it at once or with movement. */
async function present(next, ms = 0) {
  const reaches = next.output;
  if (ms) await scene.play(next, ms);
  else scene.finish(), scene.show(next);
  state = next;
  if (reaches) showOutput(reaches);
}

/** Says why a run stopped. Returns false if it goes on. */
function stopped(next) {
  const op = program.ops[next.pc];
  if (next.status === ERROR) message = `Error at ${place(op)}: ${next.error}.`;
  else if (next.status === BREAK) message = `Breakpoint at ${place(op)}.`;
  else if (next.status === STOPPED) message = "This step was stopped because it takes long. Play or step again to give it four times as long.";
  else if (next.status === WAIT) message = "Waiting for input.";
  else if (next.status === END || next.ended) message = "";
  else return false;
  return true;
}

// ----------------------------------------------------------------- loading

const inputText = () => {
  const t = $("input").value;
  return t && !t.endsWith("\n") ? t + "\n" : t;
};

function seed() {
  const s = $("seed").value.trim();
  return /^\d{1,20}$/.test(s) && BigInt(s) < 1n << 64n ? BigInt(s) : undefined;
}

/** Compiles the source and goes to its start. */
function load() {
  clearTimeout(pending);
  pending = undefined;
  playing = false;
  scene.finish();
  return alone(async () => {
    const source = $("source").value, start = seed();
    $("seed").setAttribute("aria-invalid", start === undefined);
    const problem = (s) => {
      $("problem").textContent = s ?? "";
      $("problem").hidden = !s;
    };
    if (start === undefined) return problem("The seed must be a whole number from 0 to 18446744073709551615.");
    const answer = await ask("load", { source, input: inputText(), seed: start, ended: $("input-ends").checked });
    if (answer.program.error) {
      const { line, col, error } = answer.program;
      // The version that ran before is gone from the interpreter only if this one loaded.
      return problem(`Line ${line}, column ${col}: ${error}. The scene still shows the last version that worked.`);
    }
    problem();
    // A breakpoint stays if there is still an operation in its place.
    const places = new Set([...stops].map((i) => program.ops[i]).map((op) => `${op.line}:${op.col}`));
    message = "";
    if (source === loaded) {
      scene.forget();
    } else {
      program = answer.program;
      stops = new Set(program.ops.flatMap((op, i) => places.has(`${op.line}:${op.col}`) ? [i] : []));
      scene.setProgram(program, source);
      scene.setBreaks(stops);
      scene.overview();
    }
    if (scene.follow) scene.setFollow(true);
    loaded = source;
    await ask("breaks", { ops: [...stops], count: program.ops.length });
    await present(answer.state);
    if (!program.ops.length) state.ended = true;
    refresh();
  });
}

function loadSoon() {
  clearTimeout(pending);
  pending = setTimeout(load, 350);
}

/** Loads an edit that has not been loaded yet. Returns whether it can run. */
async function ready() {
  if (pending !== undefined || loaded === undefined) await load();
  return program && $("problem").hidden && loaded === $("source").value;
}

// ----------------------------------------------------------------- running

const nextFrame = () => new Promise(requestAnimationFrame);
const speed = () => SPEEDS[$("speed").value];
const until = (time) => new Promise((done) => setTimeout(done, Math.max(0, time - performance.now())));

/** How long the movement of one step takes. */
const movement = () => $("calm").checked ? 0 : Math.min(1100, 920 / speed());

async function play() {
  if (playing || !await ready() || state.ended) return;
  playing = true;
  message = "";
  refresh();
  await alone(async () => {
    let resume = true, owed = 0, last = performance.now();
    while (playing) {
      const start = performance.now(), rate = speed();
      let next;
      if (rate <= ANIMATED) {
        next = await ask("go", { steps: 1, resume });
        if (next.step !== state.step || next.status !== MORE) await present(next, next.step === state.step ? 0 : movement());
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
      if (stopped(next) || next.ended) break;
      refresh();
      if (rate <= ANIMATED && playing) await Promise.race([until(start + 1000 / rate), new Promise((done) => { wake = done; })]);
    }
    playing = false;
    refresh();
  });
}

let wake = () => {};

function pause() {
  playing = false;
  wake();
  refresh();
}

/** Ends a run, and waits until it has. */
function halt() {
  playing = false;
  wake();
  scene.finish();
  return queue;
}

async function step() {
  await halt();
  if (!await ready() || state.ended || state.status === WAIT || state.status === ERROR) return;
  return alone(async () => {
    const next = await ask("go", { steps: 1, resume: true });
    message = "";
    // A breakpoint on the next operation is no reason to stop a single step.
    if (next.status !== BREAK) stopped(next);
    await present(next, $("calm").checked || next.step === state.step ? 0 : 750);
    refresh();
  });
}

async function back() {
  await halt();
  if (!state?.step) return;
  return alone(async () => {
    const next = await ask("back", { steps: 1 });
    message = "";
    await present(next);
    refresh();
  });
}

async function give(line, ends) {
  const input = $("input");
  if (line !== undefined) input.value = inputText() + line + "\n";
  if (ends) $("input-ends").checked = true;
  await halt();
  await alone(() => ask("input", { text: line === undefined ? "" : line + "\n", ended: Boolean(ends) }));
  state.status = MORE;
  message = "";
  refresh();
  play();
}

async function toggleBreak(i) {
  stops.has(i) ? stops.delete(i) : stops.add(i);
  scene.setBreaks(stops);
  const op = program.ops[i];
  message = `Breakpoint ${stops.has(i) ? "set" : "removed"} at ${place(op)}.`;
  if (!playing) refresh();
  await ask("breaks", { ops: [...stops], count: program.ops.length });
}

// ---------------------------------------------------------- reading a value

async function readValue({ index, cell }) {
  await halt();
  const inCell = cell !== undefined;
  const i = inCell ? BigInt(cell) - BigInt(state.mp) : BigInt(state.sp - 1 - index);
  const v = await ask("full", { cell: inCell, i });
  const n = v.digits && v.digits.length - (v.neg ? 1 : 0);
  $("value-title").textContent = inCell ? `Cell ${cell}` : i === 0n ? "Top of the stack" : `Stack, ${i} below the top`;
  $("value-size").textContent = n ? `As a number, ${n.toLocaleString("en")} digit${n === 1 ? "" : "s"}` : "As a number";
  $("value-number").textContent = v.digits ?? `${v.neg ? "-" : ""}about 2^${v.bits - 1}, which is too long to write out`;
  const bytes = fromHex(v.text);
  $("value-text").textContent = v.neg ? "A negative number is not text." : !v.bytes ? "Empty text." :
    visible(bytes).replaceAll("\\n", "\\n\n") + (v.bytes > bytes.length ? "\u2026" : "") + `\n(${v.bytes.toLocaleString("en")} byte${v.bytes === 1 ? "" : "s"})`;
  $("value").showModal();
}

// ------------------------------------------------------------------- setup

function connect() {
  const canvas = $("scene"), tip = $("tip");

  for (const { name } of data.examples) $("example").add(new Option(name));
  const own = new Option("Your own");
  own.hidden = true;
  $("example").add(own);
  const choose = (name) => {
    const e = data.examples.find((x) => x.name === name);
    if (!e) return;
    $("example").value = name;
    $("source").value = e.source;
    $("input").value = e.input;
    $("input-ends").checked = e.ends;
    $("seed").value = e.seed;
    stops.clear();
    return load();
  };
  $("example").onchange = () => choose($("example").value);

  $("source").oninput = () => { own.selected = true; loadSoon(); };
  $("input").oninput = $("input-ends").onchange = $("seed").oninput = loadSoon;
  $("break-here").onclick = async () => {
    if (!await ready()) return;
    // The last operation that starts at the cursor or before it.
    const before = $("source").value.slice(0, $("source").selectionStart).split("\n");
    const line = before.length, col = [...before.at(-1)].length + 1;
    const i = program.ops.findLastIndex((op) => op.line === line && op.col <= col);
    if (i >= 0) return toggleBreak(i);
    message = "There is no operation at the cursor.";
    refresh();
  };

  $("restart").onclick = load;
  $("play").onclick = () => playing ? pause() : play();
  $("step").onclick = step;
  $("back").onclick = back;
  $("speed").max = SPEEDS.length - 1;
  $("speed").value = 1;
  $("speed").oninput = () => {
    const s = speed();
    const words = s === FASTEST ? "as fast as it can" : `${s.toLocaleString("en")} step${s === 1 ? "" : "s"}/s`;
    $("speed-now").textContent = words;
    $("speed").setAttribute("aria-valuetext", words);
    if (s > 1) wake();
  };
  $("speed").oninput();

  $("ask").onsubmit = (e) => {
    e.preventDefault();
    const line = $("more").value;
    $("more").value = "";
    give(line, false);
  };
  $("no-more").onclick = () => give(undefined, true);

  $("labels").onchange = () => { scene.setMode($("labels").value); listState(); };
  $("follow").onchange = () => scene.setFollow($("follow").checked);
  $("overview").onclick = () => {
    $("follow").checked = false;
    scene.setFollow(false);
  };
  const calm = matchMedia("(prefers-reduced-motion: reduce)");
  const setCalm = () => { scene.calm = $("calm").checked; };
  $("calm").checked = calm.matches;
  $("calm").onchange = setCalm;
  calm.onchange = () => { $("calm").checked = calm.matches; setCalm(); };
  setCalm();
  $("as-text").ontoggle = listState;

  // A click, unlike a drag, ends where it started.
  let down;
  canvas.addEventListener("pointerdown", (e) => { down = [e.clientX, e.clientY]; tip.hidden = true; });
  canvas.addEventListener("pointerup", (e) => {
    if (!down || Math.hypot(e.clientX - down[0], e.clientY - down[1]) > 5) return;
    const hit = scene.pick(e.clientX, e.clientY);
    if (!hit) return;
    if (hit.op !== undefined) toggleBreak(hit.op);
    else readValue(hit);
  });
  canvas.addEventListener("pointermove", (e) => {
    if (e.buttons || e.pointerType === "touch") return void (tip.hidden = true);
    const hit = scene.pick(e.clientX, e.clientY);
    canvas.style.cursor = hit ? "pointer" : "";
    tip.hidden = !hit;
    if (!hit) return;
    tip.textContent = "";
    const bold = (s) => Object.assign(document.createElement("b"), { textContent: s });
    if (hit.op !== undefined) {
      const op = program.ops[hit.op], kind = kinds[op.kind];
      const effect = Object.assign(document.createElement("code"), { textContent: kind.stack === "-" ? "" : kind.stack });
      tip.append(bold(label3(op.text, 30)), ` ${kind.help}. `, effect, document.createElement("br"),
        stops.has(hit.op) ? "Click to remove the breakpoint" : "Click to set a breakpoint");
    } else {
      tip.append(hit.cell !== undefined ? `Cell ${hit.cell}: ` : "", bold(label(hit.value, $("labels").value, 28)),
        document.createElement("br"), "Click to read it in full");
    }
    const r = canvas.getBoundingClientRect();
    const x = e.clientX - r.left + 14, y = e.clientY - r.top + 16;
    tip.style.left = `${Math.min(x, r.width - tip.offsetWidth - 8)}px`;
    tip.style.top = `${y + tip.offsetHeight > r.height ? y - tip.offsetHeight - 30 : y}px`;
  });
  canvas.addEventListener("pointerleave", () => { tip.hidden = true; });

  addEventListener("keydown", (e) => {
    const at = e.target;
    if (e.metaKey || e.ctrlKey || e.altKey || $("value").open) return;
    if (at.matches("textarea, input, select, summary, pre") || (at.matches("button") && e.key === " ")) return;
    const f = { " ": $("play").onclick, ArrowRight: step, ArrowLeft: back, Home: load }[e.key];
    if (!f) return;
    e.preventDefault();
    f();
  });

  let moved = false;
  scene.controls.addEventListener("start", () => { moved = true; });
  $("overview").addEventListener("click", () => { moved = false; });
  new ResizeObserver(() => {
    scene.resize();
    if (!moved && !scene.follow) scene.overview();
  }).observe(canvas);
  const frame = (now) => {
    scene.frame(now);
    requestAnimationFrame(frame);
  };
  requestAnimationFrame(frame);
  return choose("fibonacci");
}

/** Resolves when nothing is running or about to. For tests. */
async function idle() {
  for (let last; last !== queue;) {
    last = queue;
    await last;
    await new Promise((done) => setTimeout(done, 5));
  }
}

async function main() {
  try {
    kinds = await startWorker();
    scene = new Scene($("scene"), kinds, () => {
      const r = $("output").getBoundingClientRect();
      return { x: r.left + r.width / 2, y: r.top + 60 };
    });
  } catch (e) {
    console.error(e);
    $("status").textContent = `The visualizer cannot start in this browser: ${e.message}. It needs WebAssembly and WebGL 2.`;
    return;
  }
  // For tests and for looking around in the console.
  window.ppmp = { scene, ask, get state() { return state; }, get playing() { return playing; }, idle };
  await connect();
}
main();
