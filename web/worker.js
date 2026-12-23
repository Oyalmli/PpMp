// Runs the interpreter in the background. The page asks and this answers;
// it never runs on by itself, so a pause is just the page not asking again.
import { Engine, MORE } from "./engine.js";

let engine, module, shown = "";

const same = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);

function state(status) {
  const s = engine.view();
  s.status = status;
  if (status === 2) s.error = engine.error();
  // The output is sent only when it changed.
  const output = engine.output();
  if (shown === null || !same(output, shown)) s.output = shown = output;
  return s;
}

const answers = {
  start({ wasm }) {
    module = new WebAssembly.Module(wasm);
    engine = new Engine(module);
    return engine.kinds();
  },
  load({ source, input, seed, ended }) {
    const program = engine.load(source, seed);
    if (program.error) return { program };
    engine.input(input, ended);
    shown = null;
    return { program, state: state(MORE) };
  },
  breaks({ ops, count }) {
    const set = new Set(ops);
    for (let i = 0; i < count; i++) engine.setBreak(i, set.has(i));
  },
  go: ({ steps, resume }) => state(engine.go(steps, resume)),
  goFor: ({ ms, resume }) => state(engine.goFor(ms, resume)),
  back({ steps }) {
    engine.back(steps);
    return state(MORE);
  },
  input: ({ text, ended }) => engine.input(text, ended),
  full: ({ where, i }) => engine.full(where, i),
};

self.onmessage = ({ data: { id, ask, ...rest } }) => {
  try {
    self.postMessage({ id, answer: answers[ask](rest) });
  } catch (e) {
    self.postMessage({ id, error: String(e?.message ?? e) });
  }
};
