// Tests the visualizer in a browser without a window. The page is opened
// from disk, as it must not need a server.
//
//   node tests/visualizer.mjs [name-pattern]
//
// This needs Chrome, Chromium or Edge. PPMP_BROWSER names another one.
import { spawn, execFileSync } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from "node:fs";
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

/** What the code that runs in the page can use: writing, switching and
 *  pressing keys as someone would, through the events of the page. */
const HELP = `const $ = (id) => document.getElementById(id), sleep = (ms) => new Promise((d) => setTimeout(d, ms)), soon = () => sleep(0);
  const type = async (id, text) => {
    const el = $(id);
    Object.getOwnPropertyDescriptor(Object.getPrototypeOf(el), "value").set.call(el, text);
    el.dispatchEvent(new Event("input", { bubbles: true }));
    await soon();
  };
  const turn = async (id, on) => { if (($(id).ariaChecked === "true") !== on) $(id).click(); await soon(); };
  const press = async (el, key) => { el.dispatchEvent(new KeyboardEvent("keydown", { key, code: key, bubbles: true, cancelable: true })); await soon(); };`;

/** A tab with the visualizer open. */
class Page {
  static async open(browser, { width = 1440, height = 860, calm = false, dark = false } = {}) {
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
    await p.send("Emulation.setEmulatedMedia", { features: [{ name: "prefers-reduced-motion", value: calm ? "reduce" : "no-preference" }, { name: "prefers-color-scheme", value: dark ? "dark" : "light" }] });
    // Every test starts with the first layout; a reload keeps what was changed.
    await p.send("Page.addScriptToEvaluateOnNewDocument", { source: "if (!sessionStorage.open) localStorage.clear(), sessionStorage.open = 1;" });
    await p.send("Page.navigate", { url: `file://${root}build/visualizer.html` });
    await p.until("window.ppmp?.state");
    return p;
  }
  send(method, params) { return this.browser.send(method, params, this.session); }
  async run(code) {
    const r = await this.send("Runtime.evaluate", { expression: `(async () => { ${HELP} ${code} })()`, awaitPromise: true, returnByValue: true });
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
  async load(source, { input = "", ends = false } = {}) {
    await this.run(`await type("source", ${JSON.stringify(source)}); await type("input", ${JSON.stringify(input)});
      await turn("input-ends", ${ends}); $("restart").click(); await ppmp.idle();`);
  }
  /** Moves the slider with the keyboard. */
  speed(steps) {
    const i = [0.5, 1, 2, 4, 8, 15, 30, 60, 250, 1000, 10000, 100000, 1000000, Infinity].indexOf(steps);
    return this.run(`const thumb = $("speed").querySelector("[role=slider]"); await press(thumb, "Home");
      for (let i = 0; i < ${i}; i++) await press(thumb, "ArrowRight");
      if (thumb.getAttribute("aria-valuenow") !== "${i}") throw new Error("the speed is " + thumb.getAttribute("aria-valuenow"));`);
  }
  /** Does something in the settings, which are open only for that long. */
  settings(code) {
    return this.run(`$("settings").click(); await sleep(30); ${code}; await press($("calm"), "Escape"); await sleep(150);`);
  }
  /** Chooses an example from the list. */
  example(name) {
    return this.run(`await press($("example"), "Enter"); await sleep(30);
      const option = [...document.querySelectorAll("[role=option]")].find((o) => o.textContent === "${name}");
      option.focus(); await press(option, "Enter"); await sleep(30); await ppmp.idle();`);
  }
  /** Opens a panel that is closed. */
  open(id) { return this.run(`if ($("toggle-${id}").ariaExpanded === "false") $("toggle-${id}").click(); await sleep(250);`); }
  state() { return this.run("await ppmp.idle(); return ppmp.state"); }
  text(id) { return this.run(`return $("${id}").textContent`); }
  async mouse(x, y) {
    await this.send("Input.dispatchMouseEvent", { type: "mouseMoved", x, y });
    await this.send("Input.dispatchMouseEvent", { type: "mousePressed", x, y, button: "left", clickCount: 1 });
    await this.send("Input.dispatchMouseEvent", { type: "mouseReleased", x, y, button: "left", clickCount: 1 });
  }
  async drag(from, to) {
    const send = (type, [x, y], buttons) => this.send("Input.dispatchMouseEvent", { type, x, y, button: "left", buttons, clickCount: 1 });
    await send("mousePressed", from, 1);
    for (const t of [0.3, 0.7, 1]) await send("mouseMoved", from.map((a, i) => a + (to[i] - a) * t), 1);
    await send("mouseReleased", to, 0);
    await sleep(300);
  }
  /** Where something in a view is on the page: "program" or "tape". */
  spot(code, view = "program") {
    return this.run(`const s = ppmp.scene; for (const v of Object.values(s.views)) v.scene.updateMatrixWorld(true);
      const p = s.views["${view}"].toCanvas(${code}), r = s.canvas.getBoundingClientRect();
      return [r.left + p.x, r.top + p.y];`);
  }
  rect(id) { return this.run(`const r = $("${id}").getBoundingClientRect(); return { x: r.x, y: r.y, w: r.width, h: r.height };`); }
  async key(key) {
    await this.send("Input.dispatchKeyEvent", { type: "keyDown", key, text: key === " " ? " " : undefined });
    await this.send("Input.dispatchKeyEvent", { type: "keyUp", key });
  }
  async close() {
    this.browser.listeners.delete(this.listen);
    await this.browser.send("Target.closeTarget", { targetId: this.target });
  }
}

const native = (file, input, ...args) => execFileSync(join(root, "ppmp"), ["run", file, ...args], { input, encoding: "utf8" });
const plain = (text) => text.replace(/\x1b\[[\d;]*m/g, "");  // without the codes for colors

const tests = {
  async examples_give_the_output_of_ppmp_run(p) {
    await p.speed(Infinity);
    const names = readdirSync(join(root, "examples")).filter((n) => n.endsWith(".ppmp") && n !== "ping.ppmp").map((n) => n.slice(0, -5));
    eq(await p.run("await press($('example'), 'Enter'); await sleep(30); const o = [...document.querySelectorAll('[role=option]')]; const names = o.map((x) => x.textContent); await press(o[0], 'Escape'); return names"), names.sort(), "the list of examples");
    for (const name of names) {
      const file = join(root, "examples", name + ".ppmp");
      await p.example(name);
      eq(await p.text("example"), name);
      if (name.startsWith("klokkekabal")) {
        eq(await p.run("return ppmp.ui.seed"), "", "it is not seeded");
        await p.settings("await type('seed', '42'); $('restart').click(); await ppmp.idle()");
      }
      const [input, ends] = await p.run("return [$('input').value, $('input-ends').ariaChecked === 'true']");
      if (name === "fibonacci") {
        await p.run("$('play').click()");
        await p.until("ppmp.state.step > 20000");
        await p.click("play");
        ok((await p.text("output")).startsWith("(only the end is kept)"), "the output is cut");
        continue;
      }
      if (name === "klokkekabal_pappa") { // all its decks take too long here
        await p.run("$('play').click()");
        await p.until("ppmp.state.step > 3000000");
        await p.click("play");
        eq(await p.text("output"), "", "nothing is shown before a round is over");
        const fewer = join(mkdtempSync(join(tmpdir(), "ppmp-fewer-")), "fewer.ppmp"), text = readFileSync(file, "utf8")
          .replace("'rounds{100}  'threads{1000}  'decks{1000}", "'rounds{2}  'threads{5}  'decks{20}")
          .replace(/^.*'(clock|timing|speed)\b.*\n/gm, ""); // as in web/build.mjs
        writeFileSync(fewer, text);
        await p.load(text);
        await p.click("play");
        await p.until("ppmp.state.ended");
        const shown = await p.text("output");
        ok(shown.length > 1000 && native(fewer, "", "--seed", "42") === shown, "all is the same with fewer decks");
        rmSync(join(fewer, ".."), { recursive: true });
        continue;
      }
      await p.click("play");
      eq([name, await p.text("output"), (await p.state()).ended], [name, plain(native(file, input, ...(["dice", "klokkekabal"].includes(name) ? ["--seed", "42"] : []))), true], ends ? "with end of input" : "");
    }
    ok(p.requests.every((u) => /^(file|blob|data):/.test(u)), `asked the network for ${p.requests}`);
  },

  async colors_in_the_output(p) {
    await p.speed(Infinity);
    await p.load(String.raw`"a\x1b[38;5;196mb\x1b[97;48;5;34mc\x1b[0md\x1b[31;1me\x1b[39mf\x1b[m<i>\x1b[2J"w`);
    await p.click("play");
    const spans = "[...$('output').querySelectorAll('span[style]')].map((e) => { const s = getComputedStyle(e); return [e.textContent, s.color, s.backgroundColor, s.fontWeight]; })";
    const none = "rgba(0, 0, 0, 0)";
    const [b, c, e, f, ...more] = await p.run(`return ${spans}`);
    eq([b, c, e], [["b", "rgb(255, 0, 0)", none, "400"], ["c", "rgb(255, 255, 255)", "rgb(0, 175, 0)", "400"], ["e", "rgb(209, 52, 56)", none, "700"]]);
    eq([f[0], f[1], f[3], more], ["f", await p.run("return getComputedStyle($('output')).color"), "700", []]);
    eq(await p.text("output"), "abcdef<i>\x1b[2J", "the codes are gone, and others are left alone");
  },

  // Every operation that the language tests run is moved through, and the
  // boxes must then show the state.
  async movements_end_in_the_right_state(p) {
    const sources = [];
    for (const f of readdirSync(join(root, "tests")).filter((n) => /^(ops|spec|errors|map|threads)\.test$/.test(n))) {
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
            if (i % 9 === 0) s.draw();
            const bad = s.tower.find(({ box }) => ![...box.position.toArray(), ...box.scale.toArray()].every(Number.isFinite));
            if (bad) throw new Error("a box is nowhere");
            s.finish();
            const values = [...s.tower].sort((a, b) => a.index - b.index).map((e) => e.box.value);
            if (JSON.stringify(values) !== JSON.stringify(next.stack.slice(-Math.min(10, next.stack.length)))) throw new Error("the tower shows " + values);
            for (const [i, v] of next.cells) {
              const col = [...s.tape.columns.values()].find((c) => String(s.tape.origin + BigInt(c.rel)) === String(BigInt(next.mp) + BigInt(i)));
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
    eq(r.seen, kinds - 1, "every kind of operation but I, which a page cannot do");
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
    await p.run("$('view-program').focus()");
    for (const k of ["ArrowRight", "ArrowRight", "ArrowRight", "ArrowLeft"]) await p.key(k), await p.state();
    eq((await p.state()).step, 2);
    await p.speed(60);
    await p.key(" ");
    await p.until("ppmp.state.ended");
    await p.run("$('view-program').focus()");
    await p.key("Home");
    await p.until("ppmp.state.step === 0");
  },

  async functions_have_one_key_each(p) {
    await p.load("'twice{2*} 5 'twice p");
    eq(await p.run("return ppmp.scene.program.ops.map((op) => [op.text, op.key])"), [["'twice{", 0], ["2", 1], ["*", 2], ["}", 3], ["}", 3], ["5", 5], ["'twice", 6], ["'twice", 6], ["p", 8]]);
    // The key stays down for both of its steps, and then the next one is marked.
    const marked = [];
    for (let i = 0; i < 9; i++) marked.push(await p.run("return ppmp.scene.here")), await p.click("step"), await p.run("ppmp.scene.finish()");
    eq(marked, [0, 3, 5, 6, 6, 1, 2, 3, 8]);
    eq(await p.run("return $('output').textContent"), "10");
  },

  async click_a_tile_for_a_breakpoint(p) {
    await p.load("0[1+:9<]p");
    const at = await p.spot("s.program.ops[3].top.clone()");
    await p.send("Input.dispatchMouseEvent", { type: "mouseMoved", x: at[0], y: at[1] });
    await sleep(50);
    ok(/Add/.test(await p.text("tip")), "the tip explains the operation");
    await p.mouse(...at);
    await p.until("ppmp.scene.breaks.has(3)");
    ok(/Breakpoint set at line 1, column 4/.test(await p.text("status")), await p.text("status"));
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
    await p.open("code");
    await p.run("$('source').focus(); $('source').setSelectionRange(5, 5)");
    await p.click("break-here");
    await p.until("ppmp.scene.breaks.has(3)");
  },

  async read_a_value_in_full(p) {
    await p.load('99999999999999999999999999999999999999 "Hi\\nthere"s 7_');
    await p.speed(Infinity);
    await p.click("play");
    await p.mouse(...await p.spot("s.tower.find((e) => e.index === 0).box.position.clone().setZ(s.towerAt.z + 0.46)"));
    await p.until("$('value')");
    eq([await p.text("value-title"), await p.text("value-number")], ["Stack, 1 below the top", "9".repeat(38)]);
    ok(/38 digits/.test(await p.text("value-size")), await p.text("value-size"));
    await p.run("await sleep(150); await press($('value'), 'Escape'); await sleep(300); if ($('value')) throw new Error('it stays open')");
    await p.mouse(...await p.spot("s.tape.spot(0)", "tape"));
    await p.until("$('value')");
    eq([await p.text("value-title"), await p.text("value-text")], ["Cell 0", "Hi\\n\nthere\n(8 bytes)"]);
  },

  async it_tells_which_thread_runs(p) {
    await p.load("5 3K 2{ 3D }T 3Rp");
    const line = () => p.run("return $('status').textContent.replace(/^.*(?=Step)/s, '')");
    for (const want of ["Step 0", "Step 1", "Step 2", "Step 3", "Step 4", "Step 5", "Step 6, thread 0 of 2", "Step 7, thread 0 of 2", "Step 8, thread 0 of 2",
      "Step 9, thread 1 of 2", "Step 10, thread 1 of 2", "Step 11, thread 1 of 2", "Step 12"]) {
      eq(await line(), want);
      await p.click("step");
    }
    await p.speed(Infinity);
    await p.click("play");
    eq(await p.text("output"), "6");
  },

  async the_map_has_a_panel_if_there_is_one(p) {
    const there = () => p.run("return !$('panel-map').hidden");
    eq(await there(), false);
    await p.load('5 "pear"S 1 7S 2 "pear"A 9G');
    await p.until("!$('panel-map').hidden");
    ok(/No keys yet/.test(await p.text("panel-map")), await p.text("panel-map"));
    await p.speed(Infinity);
    await p.click("play");
    const rows = () => p.run("return [...$('map-list').querySelectorAll('button')].map((b) => [...b.children].map((x) => x.textContent))");
    eq(await rows(), [["7", "1"], ['"pear"', "7"]]);
    ok(/2 keys/.test(await p.text("panel-map")), await p.text("panel-map"));
    await p.run("$('map-list').querySelectorAll('button')[1].click()");
    await p.until("$('value')");
    eq([await p.text("value-title"), await p.text("value-number")], ['Map, key "pear"', "7"]);
    await p.run("await press($('value'), 'Escape'); await sleep(300)");
    // Hiding it lasts, and a program without a map says nothing about it.
    await p.load("1 2+p");
    await p.until("$('panel-map').hidden");
    eq(await p.run("return JSON.parse(localStorage.getItem('ppmp.layout'))?.hidden ?? []"), []);
    await p.load("1 2S");
    await p.until("!$('panel-map').hidden");
  },

  async labels_switch(p) {
    await p.load('"Hello" 1');
    await p.speed(Infinity);
    await p.click("play");
    await p.open("memory");
    const show = (mode) => p.settings(`[...$("labels").querySelectorAll("button")][${["auto", "number", "text"].indexOf(mode)}].click()`).then(() => p.run(`return [ppmp.scene.tower[0].box.front.text.split("|")[0], [...$("stack-list").querySelectorAll("button")].map((b) => b.querySelector("b").textContent)]`));
    eq(await show("text"), ['"Hello"', ['"\\1"', '"Hello"']]);
    eq(await show("number"), ["478560413000", ["1", "478560413000"]]);
    eq((await show("auto"))[0], '"Hello"');
  },

  async it_asks_for_input(p) {
    await p.load("[cizg+s]gp", { input: "20" });
    await p.speed(Infinity);
    await p.click("play");
    await p.until("!$('ask').hidden");
    const send = (line) => p.run(`await type("more", "${line}"); $("ask").requestSubmit(); await new Promise((d) => setTimeout(d, 100)); await ppmp.idle();`);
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
    ok(/Line 1, column 3/.test(await p.text("status")), "it also shows when the code is closed");
    await p.load("1");
    await p.settings("await type('seed', 'x'); $('restart').click(); await ppmp.idle()");
    ok(/seed must be/.test(await p.text("problem")), await p.text("problem"));
    await p.settings("await type('seed', ''); $('restart').click(); await ppmp.idle()");
    ok(await p.run("return $('problem').hidden"), "it can be empty");
    await p.load("0xFFFFFFFFFFFFu");
    const drawn = [];
    for (let i = 0; i < 2; i++) {
      await p.click("restart");
      await p.click("step");
      await p.click("step");
      drawn.push((await p.state()).stack[0]);
    }
    ok(drawn[0] !== drawn[1], `without a seed, each start draws other numbers, and not ${drawn}`);
    await p.settings("await type('seed', '0'); $('restart').click(); await ppmp.idle()");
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
    await p.run("await type('source', '1 2 3')");
    await p.until("ppmp.scene.program.ops.length === 3");
    eq([(await p.state()).step, await p.run("return ppmp.playing"), await p.text("example")], [0, false, "Your own"]);
    // Play right after an edit runs what is in the editor.
    await p.speed(1000);
    await p.run("await type('source', '7p'); $('play').click()");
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
    await p.settings("$('follow').click()");
    await p.speed(1000);
    await p.click("play");
    eq((await p.state()).ended, true);
  },

  async the_camera_follows(p) {
    const gap = "ppmp.scene.controls.target.distanceTo(ppmp.scene.pointer.position)";
    await p.load("1$\n".repeat(30));
    ok(await p.run(`return ${gap} > 3`), "it starts with an overview");
    await p.settings("$('follow').click()");
    await p.speed(60);
    await p.run("$('play').click()");
    await p.until("ppmp.state.step > 40");
    ok(await p.run(`return ${gap} < 3`), "it stays near");
    await p.until("ppmp.state.ended");
    await p.until(`${gap} < 0.1`, 3000);
    await p.click("overview");
    ok(await p.run(`return !ppmp.scene.follow && !$('overview') && ${gap} > 3`), "and lets go");
  },

  async nothing_piles_up(p) {
    await p.example("factorial");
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
    await p.settings("if ($('calm').ariaChecked !== 'true') throw new Error('the setting of the system is not used')");
    await p.load("1 2+");
    for (let i = 0; i < 3; i++) await p.run("$('step').click(); await new Promise((d) => setTimeout(d, 60)); if (ppmp.scene.motion) throw new Error('it moves');");
    eq((await p.state()).stack, ["3"]);
  },

  async a_small_window(p) {
    const r = await p.run("return [document.documentElement.scrollWidth, innerWidth, $('view-program').getBoundingClientRect().height]");
    ok(r[0] <= r[1], `it is ${r[0]} wide in a window of ${r[1]}`);
    ok(r[2] > 250, "the program is large enough");
    // The panels are below each other, and the play bar stays in the window.
    const [program, tape, play] = [await p.rect("panel-program"), await p.rect("panel-tape"), await p.rect("play")];
    ok(tape.y >= program.y + program.h && tape.w === program.w, "the tape is below the program");
    ok(play.y + play.h <= 800, "the play button is in the window");
    // Nothing in the play bar lies over the buttons, at any width.
    await p.speed(1000000);
    for (const width of [340, 390, 520, 767, 768, 900, 1100]) {
      await p.send("Emulation.setDeviceMetricsOverride", { width, height: 800, deviceScaleFactor: 1, mobile: false });
      await sleep(80);
      const step = await p.rect("step"), status = await p.rect("status"), restart = await p.rect("restart");
      for (const id of ["speed", "speed-now"]) {
        const r = await p.rect(id);
        ok(step.x + step.w + 6 <= r.x && r.x + r.w <= width, `${id} is at ${r.x} to ${r.x + r.w} and the buttons end at ${step.x + step.w} in a window of ${width}`);
      }
      ok(status.x + status.w <= restart.x || status.y + status.h <= restart.y, `the status lies over the buttons in a window of ${width}`);
    }
  },

  async panels(p) {
    const at = async (...ids) => { const out = []; for (const id of ids) out.push(await p.rect("panel-" + id)); return out; };
    let [program, tape, output, code] = await at("program", "tape", "output", "code");
    ok(program.x === tape.x && output.x > program.x && code.h < 60, "the first layout");
    // Resize: the bars between two columns and between two panels.
    await p.drag([program.x + program.w + 6, 300], [program.x + program.w - 144, 300]);
    let now = await at("program", "output");
    ok(Math.abs(now[0].w - program.w + 150) < 3 && Math.abs(now[1].w - output.w - 150) < 3, `the column is ${now[0].w} wide, and was ${program.w}`);
    await p.drag([program.x + 200, tape.y - 6], [program.x + 200, tape.y - 106]);
    now = await at("program", "tape");
    ok(Math.abs(now[1].h - tape.h - 100) < 3, `the tape is ${now[1].h} high, and was ${tape.h}`);
    // The 3D view follows its panel.
    const view = await p.run("await sleep(50); const r = $('view-tape').getBoundingClientRect(), c = $('scene').getBoundingClientRect(), v = ppmp.scene.tape.rect; return [v.x + c.x - r.x, v.y + c.y - r.y, v.w - r.width, v.h - r.height]");
    ok(view.every((d) => Math.abs(d) < 1), `the view is off by ${view}`);
    // Move the tape above the program, and the output to a column of its own.
    await p.drag([now[1].x + 200, now[1].y + 20], [now[1].x + 200, now[0].y + 30]);
    [program, tape] = await at("program", "tape");
    ok(tape.y < program.y && tape.x === program.x, "the tape is above the program");
    const o = (await at("output"))[0];
    await p.drag([o.x + 150, o.y + 20], [22, 400]);
    [program, output] = await at("program", "output");
    ok(output.x < program.x, "the output is to the left");
    // What was written is still there, and the layout is remembered.
    await p.open("code");
    await p.run("await type('source', '1 2+')");
    await sleep(300);
    const whole = async () => (await at("program", "tape", "output", "code")).map((r) => Object.values(r).map(Math.round));
    const before = await whole();
    await p.run("location.reload()").catch(() => {});
    await sleep(300);
    await p.until("window.ppmp?.state");
    eq(await whole(), before, "after a reload");
    // The menu does the same without a mouse.
    const menu = async (id, name) => {
      await p.run(`await press($("menu-${id}"), "Enter"); await sleep(50); const item = [...document.querySelectorAll("[role=menuitem]")].find((x) => x.textContent === "${name}");
        item.focus(); await press(item, "Enter"); await sleep(400);`);
    };
    await menu("output", "Move right");
    ok((await at("output"))[0].x === (await at("program"))[0].x, "it moved into the next column");
    await menu("tape", "Hide");
    eq((await at("tape"))[0].w, 0, "it is hidden");
    // Without the tape, programs run as before.
    await p.speed(8);
    await p.load("5s g1+s gp");
    await p.click("play");
    eq([await p.text("output"), (await p.state()).ended], ["6", true]);
    await menu("program", "Enlarge");
    ok((await at("program"))[0].w > 1300 && !(await at("output"))[0].w, "it has the whole page");
    await p.run("$('toggle-program').click(); await sleep(50)");
    ok((await at("output"))[0].w > 0, "the others are back");
    await p.run("await press($('panels'), 'Enter'); await sleep(50); const item = [...document.querySelectorAll('[role=menuitem]')].at(-1); item.focus(); await press(item, 'Enter'); await sleep(400)");
    ok((await at("tape"))[0].w > 500 && (await at("code"))[0].h < 60, "the first layout is back");
  },

  // A value flies from one view to the other and lands where the cell is.
  async values_fly_between_the_views(p) {
    await p.load("5 6s g");
    const r = await p.run(`
      const s = ppmp.scene, r = (v) => [Math.round(v.x), Math.round(v.y)];
      s.show((await ppmp.ask("go", { steps: 2, resume: true })));
      const next = await ppmp.ask("go", { steps: 1, resume: true }), { box } = s.tower.find((e) => e.index === 1);
      s.play(next, 1e9);
      const goal = r(s.tape.toCanvas(s.tape.spot(0)));
      for (const f of s.motion.parts) f(0.3);
      const away = box.away;
      s.draw();
      for (const f of s.motion.parts) f(0.5999);
      const end = r(s.toCanvas(box.position));
      s.finish();
      const back = await ppmp.ask("go", { steps: 1, resume: true });
      s.play(back, 1e9);
      for (const f of s.motion.parts) f(0.031);
      const start = r(s.toCanvas(s.tower.find((e) => e.index === 1).box.position)), from = r(s.tape.toCanvas(s.tape.spot(0)));
      s.finish();
      const still = s.tower.every((e) => !e.box.away);
      $("restart").click(); await ppmp.idle();
      return { goal, end, away, start, from, still };`);
    const near = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1]) < 6;
    ok(r.away && near(r.end, r.goal), `it lands at ${r.end}, and the cell is at ${r.goal}`);
    ok(near(r.start, r.from) && r.still, `it starts at ${r.start}, and the cell is at ${r.from}`);
  },

  async the_tape_can_be_pulled(p) {
    const r = await p.rect("view-tape"), middle = () => p.run("return ppmp.scene.tape.middle");
    await p.drag([r.x + 600, r.y + 60], [r.x + 300, r.y + 60]);
    const at = await middle();
    ok(at > 2, `the middle is ${at}`);
    ok(await p.run("return !$('value')"), "a pull is not a click");
    for (let i = 0; i < 12; i++) await p.drag([r.x + 700, r.y + 60], [r.x + 20, r.y + 60]);
    ok(await middle() <= 40 && await p.run("return ppmp.scene.tape.middle + ppmp.scene.tape.half") <= 40.01, "it stops where the cells are not known");
  },

  async light_and_dark(p) {
    const now = () => p.run("return [document.documentElement.classList.contains('dark'), getComputedStyle($('panel-output')).backgroundColor, ppmp.scene.shadows.opacity]");
    const light = await now();
    eq(light[0], false);
    await p.click("theme");
    const dark = await now();
    ok(dark[0] && dark[1] !== light[1] && dark[2] !== light[2], `${light} became ${dark}`);
    await p.run("location.reload()").catch(() => {});
    await sleep(300);
    await p.until("window.ppmp?.state");
    eq(await now(), dark, "it is remembered");
    await p.click("theme");
    eq(await now(), light);
    await p.run("localStorage.removeItem('ppmp.theme')");
  },

  async dark_like_the_system(p) {
    eq(await p.run("return [document.documentElement.classList.contains('dark'), ppmp.scene.theme.shadow === ppmp.scene.shadows.opacity, $('theme').ariaLabel]"), [true, true, "Light mode"]);
  },

  async the_source_has_colours(p) {
    await p.open("code");
    const source = '# \u00e9 comment "x"\n"a#\\"<b>" 12+0xfF 0b10 0o17:s{w}$ \'gcd{\'gcd}"close n"I';
    await p.load(source);
    const parts = () => p.run("return [...$('colours').querySelectorAll('.th-token')].map((e) => [e.textContent, e.className.replace('th-token th-', '')])");
    eq(await parts(), [['# \u00e9 comment "x"', "comment"], ['"a#\\"<b>"', "string"], ["12", "number"], ["+", "operator"], ["0xfF", "hex"], ["0b10", "binary"], ["0o17", "octal"], [":", "variable"], ["s", "property"], ["{", "keyword"], ["w", "function"], ["}", "keyword"], ["$", "variable"], ["'gcd", "keyword"], ["{", "keyword"], ["'gcd", "keyword"], ["}", "keyword"], ['"close n"', "string"], ["I", "function"]]);
    eq(await p.run("return $('colours').textContent"), source + "\n", "the same text as in the field");
    // The next operation is marked, also after a letter of two bytes.
    const here = () => p.run("return [...$('colours').querySelectorAll('.here')].map((e) => e.textContent).join()");
    eq(await here(), '"a#\\"<b>"');
    await p.click("step");
    eq(await here(), "12");
    // The letters lie where the cursor thinks they are.
    const r = await p.run("const f = (e) => { const s = getComputedStyle(e), r = e.getBoundingClientRect(); return [r.x, r.y, r.width, s.fontSize, s.fontFamily, s.lineHeight, s.padding, s.letterSpacing]; }; return [f($('colours')), f($('source'))]");
    eq(r[0], r[1]);
  },
};
const options = { reduced_motion: { calm: true }, a_small_window: { width: 390, height: 800 }, dark_like_the_system: { dark: true } };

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
process.exit(failed ? 1 : 0);
