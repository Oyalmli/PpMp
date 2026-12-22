// Tests the visualizer in a browser without a window. The page is opened
// from disk, as it must not need a server.
//
//   node tests/visualizer.mjs [name-pattern]
//
// This needs Chrome, Chromium or Edge. PPMP_BROWSER names another one.
import { spawn, execFileSync } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, readdirSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("..", import.meta.url));
const pattern = process.argv[2] ?? "";
const browser = process.env.PPMP_BROWSER ?? [
  "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
  "/Applications/Chromium.app/Contents/MacOS/Chromium",
  "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
  "/usr/bin/google-chrome", "/usr/bin/chromium", "/usr/bin/chromium-browser",
].find(existsSync);
if (!browser) {
  console.log("no browser found, so the visualizer was not tested");
  process.exit(0);
}

/** A browser of its own, as only the tab in front of one draws. */
class Browser {
  static async start() {
    const b = new Browser();
    b.profile = mkdtempSync(join(tmpdir(), "ppmp-browser-"));
    b.chrome = spawn(browser, ["--headless=new", "--remote-debugging-port=0", `--user-data-dir=${b.profile}`, "--no-first-run",
      "--no-default-browser-check", "--disable-extensions", "--disable-background-networking", "--window-size=1440,860", "about:blank"], { stdio: ["ignore", "ignore", "pipe"] });
    b.gone = new Promise((done) => b.chrome.on("exit", done));
    const address = await new Promise((yes, no) => {
      let text = "";
      b.chrome.stderr.on("data", (d) => {
        const m = /DevTools listening on (ws:\S+)/.exec(text += d);
        if (m) yes(m[1]);
      });
      b.gone.then(() => no(new Error("the browser ended: " + text)));
      setTimeout(() => no(new Error("the browser did not start: " + text)), 20000).unref();
    });
    b.socket = new WebSocket(address);
    await new Promise((done) => { b.socket.onopen = done; });
    b.waiting = new Map();
    b.listeners = new Set();
    b.sent = 0;
    b.socket.onmessage = ({ data }) => {
      const m = JSON.parse(data);
      if (m.id) b.waiting.get(m.id)(m), b.waiting.delete(m.id);
      else for (const f of b.listeners) f(m);
    };
    return b;
  }
  send(method, params = {}, sessionId) {
    return new Promise((yes, no) => {
      this.waiting.set(++this.sent, (m) => m.error ? no(new Error(`${method}: ${m.error.message}`)) : yes(m.result));
      this.socket.send(JSON.stringify({ id: this.sent, method, params, sessionId }));
    });
  }
  async stop() {
    this.socket.close();
    this.chrome.kill();
    await this.gone;
    rmSync(this.profile, { recursive: true, force: true, maxRetries: 5 });
  }
}

const sleep = (ms) => new Promise((done) => setTimeout(done, ms));
const eq = (got, want, what = "") => {
  if (JSON.stringify(got) !== JSON.stringify(want)) throw new Error(`${what}\n    expected ${JSON.stringify(want)}\n    got      ${JSON.stringify(got)}`);
};
const ok = (x, what) => { if (!x) throw new Error(what); };

/** A tab with the visualizer open. */
class Page {
  static async open(browser, { width = 1440, height = 860, calm = false } = {}) {
    const p = new Page();
    p.browser = browser;
    const { targetId } = await browser.send("Target.createTarget", { url: "about:blank" });
    p.target = targetId;
    p.session = (await browser.send("Target.attachToTarget", { targetId, flatten: true })).sessionId;
    p.problems = [];
    p.requests = [];
    browser.listeners.add(p.listen = (m) => {
      if (m.sessionId !== p.session) return;
      if (m.method === "Runtime.exceptionThrown") p.problems.push(m.params.exceptionDetails.exception?.description ?? m.params.exceptionDetails.text);
      if (m.method === "Runtime.consoleAPICalled" && ["error", "warning"].includes(m.params.type)) p.problems.push(m.params.args.map((a) => a.description ?? a.value).join(" "));
      if (m.method === "Network.requestWillBeSent") p.requests.push(m.params.request.url);
    });
    for (const domain of ["Runtime", "Page", "Network"]) await p.send(`${domain}.enable`);
    await p.send("Emulation.setDeviceMetricsOverride", { width, height, deviceScaleFactor: 1, mobile: false });
    await p.send("Emulation.setEmulatedMedia", { features: [{ name: "prefers-reduced-motion", value: calm ? "reduce" : "no-preference" }] });
    await p.send("Page.navigate", { url: `file://${root}build/visualizer.html` });
    await p.until("window.ppmp?.state");
    return p;
  }
  send(method, params) { return this.browser.send(method, params, this.session); }
  async run(code) {
    const r = await this.send("Runtime.evaluate", { expression: `(async () => { const $ = (id) => document.getElementById(id); ${code} })()`, awaitPromise: true, returnByValue: true });
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
    return r.result.value;
  }
  async until(what, ms = 15000) {
    const end = Date.now() + ms;
    while (!await this.run(`return Boolean(${what})`)) {
      if (Date.now() > end) throw new Error(`never saw: ${what}\n    status: ${await this.run("return $('status').textContent")}`);
      await sleep(20);
    }
  }
  click(id) { return this.run(`$("${id}").click(); await ppmp.idle();`); }
  /** Loads a program as if it was typed. */
  async load(source, { input = "", ends = false, seed = "0" } = {}) {
    await this.run(`$("source").value = ${JSON.stringify(source)}; $("input").value = ${JSON.stringify(input)};
      $("input-ends").checked = ${ends}; $("seed").value = "${seed}"; $("restart").click(); await ppmp.idle();`);
  }
  speed(steps) {
    const i = [0.5, 1, 2, 4, 8, 15, 30, 60, 250, 1000, 10000, 100000, 1000000, Infinity].indexOf(steps);
    return this.run(`$("speed").value = ${i}; $("speed").dispatchEvent(new Event("input"));`);
  }
  state() { return this.run("await ppmp.idle(); return ppmp.state"); }
  text(id) { return this.run(`return $("${id}").textContent`); }
  async mouse(x, y) {
    await this.send("Input.dispatchMouseEvent", { type: "mouseMoved", x, y });
    await this.send("Input.dispatchMouseEvent", { type: "mousePressed", x, y, button: "left", clickCount: 1 });
    await this.send("Input.dispatchMouseEvent", { type: "mouseReleased", x, y, button: "left", clickCount: 1 });
  }
  /** Where something in the scene is on the page. */
  spot(code) {
    return this.run(`const s = ppmp.scene; s.scene.updateMatrixWorld(true); s.camera.updateMatrixWorld(true);
      const p = (${code}).project(s.camera), r = s.canvas.getBoundingClientRect();
      return [r.left + (p.x + 1) / 2 * r.width, r.top + (1 - p.y) / 2 * r.height];`);
  }
  async key(key) {
    await this.send("Input.dispatchKeyEvent", { type: "keyDown", key, text: key === " " ? " " : undefined });
    await this.send("Input.dispatchKeyEvent", { type: "keyUp", key });
  }
  async close() {
    this.browser.listeners.delete(this.listen);
    await this.browser.send("Target.closeTarget", { targetId: this.target });
  }
}

const native = (file, input, ...args) => execFileSync(join(root, "ppmp"), ["run", file, ...args], { input, encoding: "latin1" });

const tests = {
  async examples_give_the_output_of_ppmp_run(p) {
    await p.speed(Infinity);
    for (const name of await p.run("return [...$('example').options].map((o) => o.value)")) {
      const file = join(root, "examples", name + ".ppmp");
      if (!existsSync(file)) continue;
      await p.run(`$("example").value = "${name}"; $("example").onchange(); await ppmp.idle();`);
      const [input, ends] = await p.run("return [$('input').value, $('input-ends').checked]");
      if (name === "fibonacci") {
        await p.run("$('play').click()");
        await p.until("ppmp.state.step > 20000");
        await p.click("play");
        ok((await p.text("output")).startsWith("(only the end is kept)"), "the output is cut");
        continue;
      }
      await p.click("play");
      eq([name, await p.text("output"), (await p.state()).ended], [name, native(file, input, ...(name === "dice" ? ["--seed", "42"] : [])), true], ends ? "with end of input" : "");
    }
    ok(p.requests.every((u) => /^(file|blob|data):/.test(u)), `asked the network for ${p.requests}`);
  },

  // Every operation that the language tests run is moved through, and the
  // boxes must then show the state.
  async movements_end_in_the_right_state(p) {
    const sources = [];
    for (const f of readdirSync(join(root, "tests")).filter((n) => /^(ops|spec|errors)\.test$/.test(n))) {
      for (const c of readFileSync(join(root, "tests", f), "utf8").split(/^### /m).slice(1)) {
        if (/^--- norun|--max-memory/m.test(c)) continue;
        const [head, ...rest] = c.split(/^--- /m);
        const input = rest.find((r) => r.startsWith("in\n"))?.slice(3) ?? "";
        const source = head.slice(head.indexOf("\n") + 1);
        if (source.length < 600) sources.push([source, input]);
      }
    }
    const r = await p.run(`
      const s = ppmp.scene, wrong = [], seen = new Set();
      let steps = 0;
      for (const [source, input] of ${JSON.stringify(sources)}) {
        const a = await ppmp.ask("load", { source, input, seed: 0n, ended: true });
        if (a.program.error || !a.program.ops.length) continue;
        s.finish(); s.setProgram(a.program, source); s.show(a.state);
        let state = a.state;
        for (let i = 0; i < 60 && !state.ended; i++) {
          const next = await ppmp.ask("go", { steps: 1, resume: true });
          if (next.status > 1 || next.step === state.step) break;
          const op = a.program.ops[state.pc];
          seen.add(op.kind);
          try {
            s.play(next, 1e9);
            if (!s.motion) throw new Error("it did not move");
            for (const t of [0, 0.02, 0.17, 0.33, 0.5, 0.66, 0.81, 0.97, 1]) for (const f of s.motion.parts) f(t);
            if (i % 9 === 0) s.renderer.render(s.scene, s.camera);
            const bad = s.tower.find(({ box }) => ![...box.position.toArray(), ...box.scale.toArray()].every(Number.isFinite));
            if (bad) throw new Error("a box is nowhere");
            s.finish();
            const values = [...s.tower].sort((a, b) => a.index - b.index).map((e) => e.box.value);
            if (JSON.stringify(values) !== JSON.stringify(next.stack.slice(-Math.min(10, next.stack.length)))) throw new Error("the tower shows " + values);
            for (const [i, v] of next.cells) {
              const col = [...s.columns.values()].find((c) => String(s.origin + BigInt(c.rel)) === String(BigInt(next.mp) + BigInt(i)));
              if (col && JSON.stringify(col.value) !== JSON.stringify(v)) throw new Error("a column shows " + col.value);
            }
          } catch (e) { wrong.push(source + " at " + op.text + ": " + e.stack); s.motion = undefined; break; }
          state = next; steps++;
        }
      }
      $("restart").click(); await ppmp.idle();
      return { wrong, seen: seen.size, steps };`);
    eq(r.wrong.slice(0, 3), []);
    const kinds = await p.run("return (await ppmp.ask('start', { wasm: Uint8Array.from(atob(JSON.parse($('data').textContent).wasm), (c) => c.charCodeAt(0)) })).length");
    eq(r.seen, kinds, "every kind of operation");
    ok(r.steps > 1000, `only ${r.steps} steps`);
  },

  async step_back_and_restart(p) {
    await p.load("1 2+:p");
    for (let i = 0; i < 3; i++) await p.click("step");
    let s = await p.state();
    eq([s.step, s.stack], [3, ["3"]]);
    await p.click("back");
    s = await p.state();
    eq([s.step, s.stack], [2, ["1", "2"]]);
    for (let i = 0; i < 3; i++) await p.click("step");
    s = await p.state();
    eq([s.step, s.ended, await p.text("output")], [5, true, "3"]);
    ok(await p.run("return $('step').disabled && $('play').disabled"), "nothing is left to run");
    await p.click("restart");
    eq([(await p.state()).step, await p.text("output")], [0, ""]);
  },

  async keys(p) {
    await p.load("1 2 3 4 5 6 7 8 9");
    await p.run("$('scene').focus()");
    for (const k of ["ArrowRight", "ArrowRight", "ArrowRight", "ArrowLeft"]) await p.key(k), await p.state();
    eq((await p.state()).step, 2);
    await p.speed(60);
    await p.key(" ");
    await p.until("ppmp.state.ended");
    await p.key("Home");
    await p.until("ppmp.state.step === 0");
  },

  async click_a_tile_for_a_breakpoint(p) {
    await p.load("0[1+:9<]p");
    const at = await p.spot("s.program.ops[3].top.clone()");
    await p.mouse(...at);
    await p.until("ppmp.scene.breaks.has(3)");
    ok(/Breakpoint set at line 1, column 4/.test(await p.text("status")), await p.text("status"));
    ok(/Add/.test(await p.text("tip")), "the tip explains the operation");
    await p.speed(1000);
    await p.click("play");
    let s = await p.state();
    eq([s.step, s.pc, s.stack], [3, 3, ["0", "1"]]);
    ok(/Breakpoint at line 1, column 4/.test(await p.text("status")), await p.text("status"));
    await p.click("play");
    s = await p.state();
    eq([s.pc, s.stack], [3, ["1", "1"]]);
    // It stays over a restart, also at a speed where each step is shown.
    await p.speed(30);
    await p.click("restart");
    await p.click("play");
    eq((await p.state()).step, 3);
    await p.mouse(...at);
    await p.until("!ppmp.scene.breaks.size");
    await p.speed(1000);
    await p.click("play");
    eq([(await p.state()).ended, await p.text("output")], [true, "9"]);
  },

  async breakpoint_at_the_cursor(p) {
    await p.load("1 2\n+p");
    await p.run("$('source').focus(); $('source').setSelectionRange(5, 5)");
    await p.click("break-here");
    await p.until("ppmp.scene.breaks.has(3)");
  },

  async read_a_value_in_full(p) {
    await p.load('99999999999999999999999999999999999999 "Hi\\nthere"s 7_');
    await p.speed(Infinity);
    await p.click("play");
    await p.mouse(...await p.spot("s.tower.find((e) => e.index === 0).box.position.clone().setZ(s.towerAt.z + 0.46)"));
    await p.until("$('value').open");
    eq([await p.text("value-title"), await p.text("value-number")], ["Stack, 1 below the top", "9".repeat(38)]);
    ok(/38 digits/.test(await p.text("value-size")), await p.text("value-size"));
    await p.run("$('value').close()");
    await p.mouse(...await p.spot("s.columns.get(0).getWorldPosition(s.camera.position.clone()).add({ x: 0, y: 0.6, z: 0.48 })"));
    await p.until("$('value').open");
    eq([await p.text("value-title"), await p.text("value-text")], ["Cell 0", "Hi\\n\nthere\n(8 bytes)"]);
  },

  async labels_switch(p) {
    await p.load('"Hello" 1');
    await p.speed(Infinity);
    await p.click("play");
    const show = (mode) => p.run(`$("labels").value = "${mode}"; $("labels").onchange(); $("as-text").open = true; $("labels").onchange();
      return [ppmp.scene.tower[0].box.front.text.split("|")[0], [...$("stack-list").querySelectorAll("button")].map((b) => b.textContent)]`);
    eq(await show("text"), ['"Hello"', ['"\\1"', '"Hello"']]);
    eq(await show("number"), ["478560413000", ["1", "478560413000"]]);
    eq((await show("auto"))[0], '"Hello"');
  },

  async it_asks_for_input(p) {
    await p.load("[cizg+s]gp", { input: "20" });
    await p.speed(Infinity);
    await p.click("play");
    await p.until("!$('ask').hidden");
    const send = (line) => p.run(`$("more").value = "${line}"; $("ask").requestSubmit(); await new Promise((d) => setTimeout(d, 100)); await ppmp.idle();`);
    await send("300");
    await p.until("!$('ask').hidden");
    eq(await p.run("return $('input').value"), "20\n300\n");
    await p.run("$('no-more').click()");
    await p.until("ppmp.state.ended");
    eq([await p.text("output"), await p.run("return $('ask').hidden")], ["320", true]);
    // A restart reads the same input again.
    await p.click("restart");
    await p.click("play");
    eq([(await p.state()).ended, await p.text("output")], [true, "320"]);
  },

  async errors(p) {
    await p.load("1 0/");
    await p.speed(Infinity);
    await p.click("play");
    ok(/Error at line 1, column 4: division by zero/.test(await p.text("status")), await p.text("status"));
    eq((await p.state()).stack, ["1", "0"]);
    await p.click("back");
    eq([(await p.state()).step, await p.run("return $('step').disabled")], [1, false]);
    await p.load("1 (2");
    ok(/Line 1, column 3/.test(await p.text("problem")), await p.text("problem"));
    await p.load("1", { seed: "x" });
    ok(/seed must be/.test(await p.text("problem")), await p.text("problem"));
    await p.load("5p");
    ok(await p.run("return $('problem').hidden"), "the problem is gone");
    // An empty program is not an error.
    await p.load("# nothing");
    eq((await p.state()).ended, true);
  },

  async an_edit_loads_by_itself(p) {
    await p.speed(4);
    await p.run("$('play').click()");
    await p.until("ppmp.state.step > 1");
    await p.run("$('source').value = '1 2 3'; $('source').dispatchEvent(new Event('input'))");
    await p.until("ppmp.scene.program.ops.length === 3");
    eq([(await p.state()).step, await p.run("return ppmp.playing"), await p.run("return $('example').value")], [0, false, "Your own"]);
    // Play right after an edit runs what is in the editor.
    await p.speed(1000);
    await p.run("$('source').value = '7p'; $('source').dispatchEvent(new Event('input')); $('play').click()");
    await p.until("ppmp.state.ended");
    eq(await p.text("output"), "7");
  },

  async pause_and_speed(p) {
    await p.load("0[1+1]");
    await p.speed(Infinity);
    await p.run("window.frames3 = 0; const f = () => { frames3++; requestAnimationFrame(f); }; f(); $('play').click();");
    const before = await p.run("return [frames3, ppmp.state.step, performance.now()]");
    await sleep(1500);
    const after = await p.run("return [frames3, ppmp.state.step, performance.now()]");
    const seconds = (after[2] - before[2]) / 1000;
    ok((after[0] - before[0]) / seconds > 15, `${(after[0] - before[0]) / seconds} frames a second`);
    ok((after[1] - before[1]) / seconds > 1e6, `${(after[1] - before[1]) / seconds} steps a second`);
    const start = Date.now();
    await p.click("play");
    ok(Date.now() - start < 1000, "it pauses at once");
    const { step } = await p.state();
    await sleep(100);
    eq((await p.state()).step, step, "it stands still");
    await p.click("back");
    eq((await p.state()).step, step - 1);
    // About the speed that was asked for.
    await p.load("0[1+1]");
    await p.speed(250);
    await p.run("$('play').click()");
    await sleep(2000);
    await p.click("play");
    const n = (await p.state()).step;
    ok(n > 250 && n < 700, `${n} steps in two seconds at 250 a second`);
  },

  async a_step_that_takes_long(p) {
    await p.load("3[:*1]");
    await p.speed(Infinity);
    await p.run("$('play').click()");
    await p.until("/takes long|memory/.test($('status').textContent)", 40000);
    await p.click("back");
    ok(!/takes long/.test(await p.text("status")), "it goes back");
  },

  async far_cells_and_deep_calls(p) {
    await p.load("9223372036854775807t5s 0t7s 100t2_s {g0=!{1^@}?}$ 5");
    await p.speed(Infinity);
    await p.click("play");
    const s = await p.state();
    eq([s.ended, s.mp], [true, "100"], await p.text("status"));
    await p.load("{:{1-0g@2$}?}s 5000 g@");
    await p.click("play");
    await p.load("[1 1]");
    await p.run("$('play').click()");
    await p.until("ppmp.state.sp > 100000");
    await p.click("play");
    ok(/more below/.test(await p.run("return ppmp.scene.plateText.text")), "the plate counts the rest");
    eq(await p.run("return ppmp.scene.tower.length"), 10);
  },

  async a_large_program(p) {
    const source = Array.from({ length: 150 }, (_, i) => `{${"1 2+$".repeat(12)}}$ ${i}$`).join("\n");
    await p.load(source);
    ok((await p.run("return ppmp.scene.program.ops.length")) > 5000, "it is large");
    await p.run("$('follow').click()");
    await p.speed(1000);
    await p.click("play");
    eq((await p.state()).ended, true);
  },

  async the_camera_follows(p) {
    const gap = "ppmp.scene.controls.target.distanceTo(ppmp.scene.pointer.position)";
    await p.load("1$\n".repeat(30));
    ok(await p.run(`return ${gap} > 3`), "it starts with an overview");
    await p.click("follow");
    await p.speed(60);
    await p.run("$('play').click()");
    await p.until("ppmp.state.step > 40");
    ok(await p.run(`return ${gap} < 3`), "it stays near");
    await p.until("ppmp.state.ended");
    await p.until(`${gap} < 0.1`, 3000);
    await p.click("overview");
    ok(await p.run(`return !$('follow').checked && ${gap} > 3`), "and lets go");
  },

  async nothing_piles_up(p) {
    await p.run("$('example').value = 'factorial'; $('example').onchange(); await ppmp.idle()");
    await p.speed(Infinity);
    const count = () => p.run("await new Promise(requestAnimationFrame); await new Promise(requestAnimationFrame); const m = ppmp.scene.renderer.info.memory; return m.geometries + m.textures");
    const rounds = async () => { for (let i = 0; i < 10; i++) await p.click("restart"), await p.click("play"); };
    await rounds();
    const before = await count();
    await rounds();
    const after = await count();
    ok(after <= before + 3, `${before} parts became ${after}`);
  },

  async reduced_motion(p) {
    ok(await p.run("return $('calm').checked"), "the setting of the system is used");
    await p.load("1 2+");
    for (let i = 0; i < 3; i++) await p.run("$('step').click(); await new Promise((d) => setTimeout(d, 60)); if (ppmp.scene.motion) throw new Error('it moves');");
    eq((await p.state()).stack, ["3"]);
  },

  async a_small_window(p) {
    const r = await p.run("return [document.documentElement.scrollWidth, innerWidth, $('scene').getBoundingClientRect().height]");
    ok(r[0] <= r[1], `it is ${r[0]} wide in a window of ${r[1]}`);
    ok(r[2] > 250, "the scene is large enough");
  },
};
const options = { reduced_motion: { calm: true }, a_small_window: { width: 390, height: 800 } };

let passed = 0, failed = 0;
const left = Object.keys(tests).filter((n) => n.includes(pattern));
async function work() {
  const mine = await Browser.start();
  try {
    for (let name; (name = left.shift());) {
      let p;
      const start = Date.now();
      try {
        p = await Page.open(mine, options[name]);
        await tests[name](p);
        eq(p.problems, [], "problems in the console");
        passed++;
      } catch (e) {
        failed++;
        console.log(`FAIL ${name}: ${e.message}${p?.problems.length ? "\n    " + p.problems.slice(0, 3).join("\n    ") : ""}`);
      }
      if (process.env.PPMP_TIMES) console.log(`${name}: ${Date.now() - start} ms`);
      await p?.close();
    }
  } finally {
    await mine.stop();
  }
}
await Promise.all(Array.from({ length: Math.min(3, left.length) }, work));
console.log(`${passed} visualizer tests passed, ${failed} failed`);
process.exitCode = failed ? 1 : 0;
