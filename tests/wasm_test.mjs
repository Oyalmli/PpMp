// Runs the cases in tests/*.test in the WebAssembly build, and checks that
// going back gives the states seen on the way forward.
//
//   node tests/wasm_test.mjs [name-pattern]
//
// tests/run.sh describes the format of the cases.
import { readFileSync, readdirSync } from "node:fs";
import { Engine, MORE, END, ERROR, WAIT, STOPPED } from "../web/engine.js";

const root = new URL("..", import.meta.url);
const module = new WebAssembly.Module(readFileSync(new URL("build/ppmp.wasm", root)));
const pattern = process.argv[2] ?? "";
let passed = 0, failed = 0;

function check(name, got, want) {
  got = JSON.stringify(got);
  want = JSON.stringify(want);
  if (got === want) return void passed++;
  failed++;
  console.log(`FAIL ${name}\n  expected ${want.slice(0, 400)}\n  got      ${got.slice(0, 400)}`);
}

function cases(text) {
  const all = [];
  let now, part;
  for (const line of text.replace(/\n$/, "").split("\n")) {
    let m;
    if ((m = /^### (\S+) ?(.*)$/.exec(line))) all.push(now = { name: m[1], args: m[2], source: [] }), part = "source";
    else if (!now) continue;
    else if ((m = /^--- exit (\d+)$/.exec(line))) now.exit = +m[1];
    else if ((m = /^--- (anyerr|norun)$/.exec(line))) now[m[1]] = true;
    else if ((m = /^--- (in|out|err|trace|warn|explain)$/.exec(line))) now[part = m[1]] = [];
    else now[part].push(line);
  }
  const join = (lines) => !lines?.length ? "" : /\\c$/.test(lines.at(-1)) ? lines.join("\n").slice(0, -2) : lines.join("\n") + "\n";
  return all.map((c) => ({ ...c, source: join(c.source), in: join(c.in), out: join(c.out), err: join(c.err) }));
}

const latin = (bytes) => Buffer.from(bytes).toString("latin1");
const tail = (text) => latin(Buffer.from(text, "latin1").subarray(-16384));

function run(engine, source, input, seed) {
  const program = engine.load(Buffer.from(source, "latin1"), seed);
  if (program.error) return { err: `t.ppmp:${program.line}:${program.col}: error: ${program.error}\n`, exit: 2, program };
  engine.input(Buffer.from(input, "latin1"), true);
  const status = engine.goFor(20000);
  const state = engine.view();
  const op = program.ops[state.pc];
  return {
    program, status, state, out: latin(engine.output()), exit: status === ERROR ? 1 : 0,
    err: status === ERROR ? `t.ppmp:${op.line}:${op.col}: error: ${engine.error()}\n` : "",
  };
}

let engine = new Engine(module);
for (const file of readdirSync(new URL("tests/", root)).filter((f) => f.endsWith(".test") && f !== "system.test")) {
  for (const c of cases(readFileSync(new URL(`tests/${file}`, root), "latin1"))) {
    // A limit on memory is an argument the page does not have.
    if (c.norun || c.args.includes("--max-memory") || !c.name.includes(pattern)) continue;
    const seed = BigInt(/--seed (\S+)/.exec(c.args)?.[1] ?? 0);
    const r = run(engine, c.source, c.in, seed);
    check(`${c.name} (output)`, r.out ?? "", tail(c.out));
    if (c.anyerr) check(`${c.name} (error)`, r.err !== "", true);
    else check(`${c.name} (error)`, r.err, Buffer.from(c.err, "latin1").toString());
    check(`${c.name} (exit)`, r.exit, c.exit ?? 0);
    if (r.program.error || r.state.step > 5000) continue;

    // Forward one step at a time, then back in jumps.
    engine.load(Buffer.from(c.source, "latin1"), seed);
    engine.input(Buffer.from(c.in, "latin1"), true);
    const states = [];
    const look = () => JSON.stringify([engine.view(), latin(engine.output())]);
    states.push(look());
    while (engine.go(1) === MORE) states.push(look());
    if (states.length < 2) continue;
    let at = engine.view().step, ok = true;
    for (let k = 1; at > 0 && ok; k = (k * 7) % 23 + 1) {
      engine.back(k);
      at = Math.max(0, at - k);
      ok = look() === states[at];
    }
    check(`${c.name} (back)`, ok, true);
  }
}

if (!pattern) {
  // A page has no operating system, but the program is fine up to there.
  engine.load('"before"w 1"close n"Ip');
  check("no operating system", [engine.go(100), latin(engine.output()), engine.error()], [ERROR, "before", "I needs an operating system, and a web page does not have one"]);

  // Input that runs out, breakpoints, and an operation that takes too long.
  engine.load("nn+p");
  engine.input("5\n");
  check("waits", [engine.go(100), engine.view().step], [WAIT, 1]);
  engine.input("6\n");
  check("goes on", [engine.go(100), latin(engine.output())], [END, "11"]);

  engine.load("5[1-:]$");
  engine.setBreak(3, true);
  check("breakpoint", [engine.go(100), engine.view().step, engine.go(100), engine.view().step], [4, 3, 4, 3]);
  check("from a breakpoint", [engine.go(100, true), engine.view().step], [4, 7]);

  engine.load("3[:*1]");
  engine.patience = 50;
  let status;
  const start = performance.now();
  while ((status = engine.go(1)) === MORE) engine.patience = 50;
  check("gives up a long operation", [status, performance.now() - start < 20000], [STOPPED, true]);
  const { step } = engine.view();
  engine.back(2);
  check("and can go back", engine.view().step, step - 2);

  // Running out of memory is an error like any other.
  engine.load('"0123456789abcdef"[:,1]');
  check("runs out of memory", [engine.goFor(20000), engine.error()], [ERROR, "over the memory limit"]);
  engine.load("1 2+p");
  check("and works after that", [engine.go(10), latin(engine.output())], [END, "3"]);

  engine.load("9223372036854775807t5s_");
  engine.go(4);
  const v = engine.view();
  check("the last cell", [v.mp, v.cells], ["9223372036854775807", [[0, "5"]]]);
  engine.load('0"\u00e6"~s1 13000[:+]');
  engine.go(3);
  check("a cell in full", engine.full("cell", 0).text, "");
  engine.go(1);
  check("and after it is set", engine.full("cell", 0), { bits: 16, neg: false, digits: "42691", bytes: 2, text: "c3a6" });

  engine.load('1 2S 5 "key"S 7 2A 3G 200[::S1-:]');
  engine.go(3);
  check("the map", [engine.view().keys, engine.view().map], [1, [["2", "1", 2]]]);
  engine.go(3);
  check("a second key", engine.view().map, [["2", "1", 0], ["7955819", "5", 2]]);
  engine.go(3);
  check("adding", engine.view().map, [["2", "8", 2], ["7955819", "5", 0]]);
  check("a value of the map in full", engine.full("map", 1), { bits: 3, neg: false, digits: "5", bytes: 1, text: "05" });
  engine.go(2);
  check("a key that is not there", engine.view().map.map((k) => k[2]), [0, 0]);
  engine.go(5);
  check("only a part of a large map", [engine.view().keys, engine.view().map[1]], [3, ["200", "200", 2]]);
  engine.go(100000);
  const { keys, map } = engine.view();
  check("in order", [keys, map.length, map.slice(0, 3)], [201, 60, [["1", "1", 1], ["2", "2", 0], ["3", "3", 0]]]);
  engine.back(6);
  check("and back again", [engine.view().keys, engine.view().map[0]], [200, ["2", "2", 1]]);
  engine.load("1 2+p");
  engine.go(10);
  check("and a program without one", engine.view().map, undefined);
}

console.log(`${passed} WebAssembly checks passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
