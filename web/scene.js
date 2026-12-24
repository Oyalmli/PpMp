// The stage: the program with its stack, and the tape. Two views on one
// canvas, and the movements that go from one state to the next.
import * as THREE from "three";
import { OrbitControls } from "three/examples/jsm/controls/OrbitControls.js";
import { RoundedBoxGeometry } from "three/examples/jsm/geometries/RoundedBoxGeometry.js";
import { Text3, textMaterial, keyMaterial, fontReady, quad, GLYPH } from "./text3d.js";
import { toy, toys, toon, freeToy, disc, pin, line, lineColor } from "./toon.js";
import { GROUPS, groupOf } from "./groups.js";
import { Tape, VALUE, heightOf, valueColor } from "./tape.js";
import { digits, label } from "./values.js";
import { View } from "./view.js";

const HERE = 0x2b7fff;  // the pointer and the key it stands on
const STOP = 0xfb2c36;  // breakpoints
const CALL = 0x8e51ff;  // blocks that run and calls that wait
const THEMES = {
  light: { line: 0x18181b, board: 0x3f3f46, block: 0x5d5672, note: 0x71717a, shadow: 0.13, sky: 1.4, sun: 1.85, belt: 0x3f3f46 },
  dark: { line: 0x09090b, board: 0x3f3f46, block: 0x5d5672, note: 0xa1a1aa, shadow: 0.45, sky: 1.25, sun: 1.75, belt: 0x3f3f46 },
};

const PITCH = 0.92;     // from one box of the tower to the next
const SHOWN = 10;       // boxes of the tower that are shown
const ARCS = 12;        // waiting calls drawn
const LINE = 1.2;       // from one source line to the next, in keys
const HELD = 0.1;       // how far down the key at the pointer is
const BACK = new THREE.Vector3(0, 0.92, 1).normalize();

const clamp = (x, a, b) => Math.min(b, Math.max(a, x));
const lerp = (a, b, t) => a + (b - a) * t;
const part = (t, a, b) => clamp((t - a) / (b - a), 0, 1);
const smooth = (t) => t * t * (3 - 2 * t);
const bounce = (t) => t >= 1 ? 1 : 1 + 2.7 * (t - 1) ** 3 + 1.7 * (t - 1) ** 2;
const v3 = (x, y, z) => new THREE.Vector3(x, y, z);

/** A point on a curve from a to b that rises `high` above the straight line. */
function hop(a, b, t, high) {
  const p = a.clone().lerp(b, t);
  p.y += high * 4 * t * (1 - t);
  return p;
}

const boxShapes = new Map();
function boxShape(width) {
  const key = Math.round(width * 8);
  if (!boxShapes.has(key)) boxShapes.set(key, new RoundedBoxGeometry(key / 8, 0.86, 0.9, 4, 0.14));
  return boxShapes.get(key);
}

const KEY = 0.36;       // the height of a key

/** A key: narrower at the top. */
const keyShape = (() => {
  const shape = new RoundedBoxGeometry(0.94, KEY, 1.02, 4, 0.12), p = shape.attributes.position;
  for (let i = 0; i < p.count; i++) {
    const up = clamp(p.getY(i) / KEY + 0.5, 0, 1);
    p.setX(i, p.getX(i) - Math.sign(p.getX(i)) * 0.055 * up);
    p.setZ(i, p.getZ(i) - Math.sign(p.getZ(i)) * 0.055 * up);
  }
  return shape;
})();
const boardShape = new RoundedBoxGeometry(1, 0.4, 1, 4, 0.16);

/** A value: a box with its number or text on the front and the back. */
class Box extends THREE.Group {
  constructor(value, mode) {
    super();
    this.ink = textMaterial(VALUE.ink);
    this.body = toy(boxShape(1), toon(VALUE.number));
    this.body.userData.box = this;
    this.front = new Text3(this.ink);
    this.front.position.z = 0.455;
    this.back = new THREE.Mesh(this.front.geometry, this.ink);
    this.back.raycast = () => {};
    this.back.renderOrder = 2;
    this.back.frustumCulled = false;
    this.back.position.z = -0.455;
    this.back.rotation.y = Math.PI;
    this.add(this.body, this.front, this.back);
    this.write(value, mode);
  }

  write(value, mode) {
    this.value = value;
    this.mode = mode;
    const text = label(value, mode, 14), n = [...text].length;
    // Longer than its label shows: still a little wider for every doubling.
    const more = text.includes("\u2026") ? Math.log2(Math.max(1, digits(value) / 13)) * 0.18 : 0;
    this.width = clamp(0.62 + n * 0.3 + more, 1.1, 7);
    this.body.geometry = this.body.line.geometry = boxShape(this.width);
    this.front.set(text, 0.6, this.width - 0.3);
    this.tint(valueColor(value, mode));
  }

  tint(color) { this.body.material.color.set(color); }

  fade(opacity) {
    const { material, line } = this.body;
    material.transparent = opacity < 1;
    material.opacity = this.ink.opacity = opacity;
    line.visible = opacity === 1;
  }

  free() {
    this.removeFromParent();
    freeToy(this.body);
    this.ink.dispose();
    this.front.geometry.dispose();
  }
}

export class Scene extends View {
  /** `places` are the elements the two views are drawn in. placeOf(id) gives
   *  the middle of another panel in page coordinates. */
  constructor(canvas, places, kinds, placeOf) {
    super(places.program, 24);
    this.canvas = canvas;
    this.kinds = kinds;
    this.placeOf = placeOf;
    this.mode = "auto";
    this.follow = false;
    this.moved = false;       // someone turned the view
    this.onMoved = () => {};
    this.breaks = new Set();
    this.dirty = true;

    this.renderer = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true });
    this.renderer.setClearColor(0, 0);
    this.renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
    this.renderer.shadowMap.enabled = true;
    this.renderer.shadowMap.type = THREE.PCFShadowMap;
    this.renderer.autoClear = false;
    this.renderer.setScissorTest(true);

    this.tape = new Tape(places.tape);
    this.views = { program: this, tape: this.tape };

    const { scene } = this;
    this.light(v3(-13, 32, 12), 26);
    this.controls = new OrbitControls(this.camera, places.program);
    this.controls.maxPolarAngle = Math.PI * 0.48;
    this.controls.minDistance = 4;
    this.controls.maxDistance = 400;
    this.controls.addEventListener("change", () => { this.dirty = true; });
    this.controls.addEventListener("start", () => {
      this.goal = undefined;
      this.moved = true;
      this.onMoved();
    });

    this.note = textMaterial(0);  // writing on the ground
    this.code = new THREE.Group();
    scene.add(this.code);

    this.pointer = pin(HERE);
    scene.add(this.pointer);

    // The tower stands on a plate that says how much is below it.
    const plate = this.plate = new THREE.Group();
    this.slab = toy(disc(2.1, 0.3, 0.1), toon(0));
    this.slab.traverse((o) => { o.raycast = () => {}; });
    this.plateText = new Text3(this.note, 40);
    this.plateText.position.set(0, 0.32, 2.55);
    this.plateText.rotation.x = -0.7;
    plate.add(this.slab, this.plateText);
    scene.add(plate);
    this.tower = []; // {box, index}
    this.room = 3.4; // the height of the tower that is in view

    // Arcs back to the calls that wait.
    this.arcs = new THREE.Group();
    this.arcMaterial = toon(CALL);
    this.arcLine = line(undefined, 0.025);
    this.arcText = new Text3(textMaterial(CALL));
    this.arcText.material.depthTest = false;
    this.arcText.renderOrder = 5;
    scene.add(this.arcs, this.arcText);
    this.arcKey = "";

    this.ruler = new THREE.Group();
    const inkBar = new THREE.MeshBasicMaterial({ color: HERE });
    const unitBox = new THREE.BoxGeometry(1, 1, 1);
    this.rulerBar = new THREE.Mesh(unitBox, inkBar);
    this.rulerEnds = [new THREE.Mesh(unitBox, inkBar), new THREE.Mesh(unitBox, inkBar)];
    this.ruler.add(this.rulerBar, ...this.rulerEnds);
    this.ruler.visible = false;
    scene.add(this.ruler);

    this.ray = new THREE.Raycaster();
    this.setTheme("light");
    fontReady().then(() => { this.dirty = true; });
  }

  setTheme(name) {
    const theme = this.theme = THEMES[name];
    lineColor.set(theme.line);
    this.slab.material.color.set(theme.board);
    this.tape.belt.material.color.set(theme.belt);
    this.board?.material.color.set(theme.board);
    this.note.color.set(theme.note);
    this.arcText.material.color.set(name === "dark" ? 0xa684ff : CALL);
    for (const view of [this, this.tape]) {
      view.shadows.opacity = theme.shadow;
      view.sky.intensity = theme.sky;
      view.sun.intensity = theme.sun;
    }
    this.lit = undefined;
    if (this.program) this.#light(...this.glow);
    this.dirty = true;
  }

  // ---------------------------------------------------------------- code

  /** Builds the keyboard for a program. */
  setProgram(program, source) {
    this.finish();
    this.program = program;
    const { ops, blocks } = program;
    const bytes = new TextEncoder().encode(source), decode = new TextDecoder();
    for (const mesh of [this.tiles, this.platforms, this.stops]) mesh?.free();
    if (this.targets) this.targets.dispose(), this.targets.removeFromParent();
    if (this.writing) this.writing.geometry.dispose(), this.writing.material.dispose(), this.writing.removeFromParent();
    if (this.board) freeToy(this.board), this.board.removeFromParent();

    // Where every key is, in keys. Empty space around the code is left out.
    let firstLine = Infinity, lastLine = 1, firstCol = Infinity, lastCol = 1;
    for (const [i, op] of ops.entries()) {
      op.key = i;
      op.text = decode.decode(bytes.subarray(op.start, op.start + op.len)).split("\n")[0];
      op.wide = Math.max(1, [...op.text].length);
      op.level = 0;
      op.block = -1;
      // 'gcd is two operations, and so is the } of a function. They share a key.
      const before = ops[op.key - 1];
      if (before?.start === op.start) op.key = before.key;
      firstLine = Math.min(firstLine, op.line);
      lastLine = Math.max(lastLine, op.line);
      firstCol = Math.min(firstCol, op.col - 1);
      lastCol = Math.max(lastCol, op.col - 1 + op.wide);
    }
    if (!ops.length) firstLine = firstCol = 0;
    const lines = lastLine - firstLine + 1, cols = lastCol - firstCol;
    blocks.forEach(([open, close], b) => {
      for (let i = open; i <= close; i++) ops[i].level++, ops[i].block = b;
    });
    const deepest = ops.reduce((m, op) => Math.max(m, op.level), 0);
    const step = Math.min(0.3, 2.4 / Math.max(1, deepest));
    const scale = clamp(Math.min(1.3, 25 / cols, 13 / (lines * LINE)), 0.3, 1.3);
    const across = (col) => col - firstCol - cols / 2, along = (at) => (at - (firstLine + lastLine) / 2) * LINE;
    this.code.scale.setScalar(scale);
    this.size = { x: (cols / 2 + 0.35) * scale, z: (lines * LINE / 2 + 0.35) * scale };

    this.board = toy(boardShape, toon(this.theme.board, v3(cols - 0.3, 0, lines * LINE - 0.3)), { stretch: v3(cols - 0.3, 0, lines * LINE - 0.3) });
    this.board.position.y = 0.2;
    this.board.visible = ops.length > 0;
    this.board.traverse((o) => { o.raycast = () => {}; });
    const top = 0.4; // of the board

    // One mesh holds all keys, one all platforms and one all characters.
    const m = new THREE.Matrix4(), color = new THREE.Color();
    const tiles = this.tiles = toys(keyShape, toon(0xffffff, "each"), ops.length);
    const targets = this.targets = new THREE.InstancedMesh(new THREE.BoxGeometry(1, 1, 1), this.board.material, Math.max(1, ops.length));
    targets.visible = false;  // seen only by the mouse
    targets.count = ops.length;
    ops.forEach((op, i) => {
      if (op.key !== i) {
        op.at = ops[op.key].at;
        tiles.setMatrixAt(i, m.makeScale(0, 0, 0));
        targets.setMatrixAt(i, m);
        return;
      }
      op.at = v3(across(op.col - 1) + op.wide / 2, top + op.level * step, along(op.line));
      tiles.setMatrixAt(i, m.makeTranslation(op.at.x, op.at.y + KEY / 2, op.at.z));
      tiles.stretch(i, op.wide - 1, 0, 0);
      tiles.setColorAt(i, color.set(this.#colorOf(op)));
      targets.setMatrixAt(i, m.compose(v3(op.at.x, op.at.y + KEY / 2, op.at.z), new THREE.Quaternion(), v3(op.wide - 0.05, KEY, 1)));
    });
    this.code.add(targets);
    this.code.updateMatrixWorld(true);
    for (const op of ops) op.top = this.code.localToWorld(v3(op.at.x, op.at.y + KEY, op.at.z));

    const slabs = [];
    blocks.forEach(([open, close], b) => {
      const spans = new Map();
      for (let i = open; i <= close; i++) {
        const op = ops[i], x0 = across(op.col - 1), x1 = x0 + op.wide;
        const span = spans.get(op.line) ?? [x0, x1];
        spans.set(op.line, [Math.min(span[0], x0), Math.max(span[1], x1)]);
      }
      const level = ops[open].level;
      for (const [at, [x0, x1]] of spans) slabs.push({ b, level, x0, x1, z: along(at) });
    });
    const platforms = this.platforms = toys(new RoundedBoxGeometry(1, 0.5, 1, 3, 0.12), toon(0xffffff, "each"), slabs.length, { thick: 0.025 });
    slabs.forEach((s, i) => {
      const pad = Math.max(0.01, 0.1 - s.level * 0.02);
      platforms.setMatrixAt(i, m.makeTranslation((s.x0 + s.x1) / 2, top + s.level * step - 0.25, s.z));
      platforms.stretch(i, s.x1 - s.x0 + pad * 2 - 1, 0, LINE + pad - 1);
      platforms.setColorAt(i, color.set(this.theme.block));
    });
    this.slabs = slabs;
    this.lit = undefined;

    const glyphs = ops.reduce((n, op) => n + op.wide, 0);
    const pos = new Float32Array(glyphs * 18), uv = new Float32Array(glyphs * 12), key = new Float32Array(glyphs * 6);
    let at = 0;
    ops.forEach((op, i) => {
      if (op.key !== i) return;
      let x = op.at.x - op.wide / 2;
      const h = 0.72, w = h * GLYPH;
      for (const ch of op.text) {
        key.fill(i, at * 6, at * 6 + 6);
        quad(pos, uv, at++, ch, x + 0.5 - w / 2, -op.at.z - h / 2, w, h, op.at.y + KEY + 0.012, true);
        x++;
      }
    });
    const shape = new THREE.BufferGeometry();
    shape.setAttribute("position", new THREE.BufferAttribute(pos, 3));
    shape.setAttribute("uv", new THREE.BufferAttribute(uv, 2));
    shape.setAttribute("key", new THREE.BufferAttribute(key, 1));
    const writing = this.writing = new THREE.Mesh(shape, keyMaterial(VALUE.ink));
    writing.raycast = () => {};
    writing.renderOrder = 1;

    this.stops = toys(new THREE.SphereGeometry(0.17, 20, 14), toon(STOP, "each"), ops.length, { thick: 0.03 });
    this.code.add(this.board, platforms, tiles, writing, this.stops);

    this.here = undefined;
    this.towerAt = v3(this.size.x + 3.1, 0.3, Math.min(0, this.size.z - 2.6));
    this.plate.position.set(this.towerAt.x, 0, this.towerAt.z);
    this.room = 3.4;
    this.setBreaks(this.breaks);
    this.forget();
  }

  setBreaks(ops) {
    this.breaks = ops;
    if (!this.program) return;
    const m = new THREE.Matrix4();
    let n = 0;
    for (const i of ops) {
      const op = this.program.ops[i];
      if (!op) continue;
      this.stops.setMatrixAt(n++, m.makeTranslation(op.at.x - op.wide / 2 + 0.16, op.at.y + KEY + 0.02, op.at.z - 0.36));
    }
    this.stops.count = this.stops.line.count = n;
    this.stops.instanceMatrix.needsUpdate = true;
    this.dirty = true;
  }

  /** Where the program pointer is for an operation, also after the last. */
  #spot(pc) {
    const { ops } = this.program;
    const op = ops[Math.min(pc, ops.length - 1)];
    if (!op) return v3(0, 0.9, 0);
    const p = op.top.clone();
    if (pc >= ops.length) p.x += (op.wide / 2 + 0.75) * this.code.scale.x;
    p.y += 0.14;
    return p;
  }

  #colorOf(op) {
    return (op.text[0] === "'" ? GROUPS.flow : groupOf(this.kinds[op.kind])).color;
  }

  /** Holds the key at the pointer this far down. */
  #hold(down) {
    const op = this.program.ops[this.here];
    if (!op) return;
    this.tiles.setMatrixAt(this.here, new THREE.Matrix4().makeTranslation(op.at.x, op.at.y + KEY / 2 - down, op.at.z));
    this.tiles.instanceMatrix.needsUpdate = true;
    this.writing.material.held.value.set(this.here, down);
  }

  #mark(pc) {
    pc = this.program.ops[pc]?.key ?? pc;
    if (this.here === pc) return;
    const color = new THREE.Color(), { ops } = this.program, was = ops[this.here];
    if (was) {
      this.#hold(0);
      this.tiles.setColorAt(this.here, color.set(this.#colorOf(was)));
    }
    this.here = pc;
    this.writing.material.held.value.set(-1, 0);
    if (ops[pc]) this.tiles.setColorAt(pc, color.set(HERE));
    if (this.tiles.instanceColor) this.tiles.instanceColor.needsUpdate = true;
  }

  /** Lights the platform of a block: `glow` is 0 to 1. */
  #light(block, glow) {
    this.glow = [block, glow];
    const key = `${block} ${glow.toFixed(2)}`;
    if (this.lit === key) return;
    this.lit = key;
    const off = new THREE.Color(this.theme.block), on = new THREE.Color(CALL), c = new THREE.Color();
    this.slabs.forEach((s, i) => {
      c.copy(off).multiplyScalar(0.8 + 0.2 * s.level);
      this.platforms.setColorAt(i, s.b === block ? c.lerp(on, glow) : c);
    });
    if (this.platforms.instanceColor) this.platforms.instanceColor.needsUpdate = true;
  }

  // --------------------------------------------------------------- tower

  #towerSpot(index, floor = this.floor) {
    return v3(this.towerAt.x, this.towerAt.y + 0.45 + (index - floor) * PITCH, this.towerAt.z);
  }

  #newBox(value, index) {
    const box = new Box(value, this.mode);
    this.scene.add(box);
    const entry = { box, index };
    this.tower.push(entry);
    return entry;
  }

  #entry(index) { return this.tower.find((e) => e.index === index); }

  #rest(entry, floor) {
    const { box, index } = entry;
    this.#away(box, false);
    box.position.copy(this.#towerSpot(index, floor));
    box.rotation.set(0, 0, 0);
    // Boxes that go below the plate or come from there shrink at its edge.
    box.scale.setScalar(clamp(index - floor + 1, 0.001, 1));
  }

  /** A box that is away is drawn over both views, on its way between them. */
  #away(box, away) {
    if (Boolean(box.away) === away) return;
    box.away = away;
    box.traverse((o) => o.layers.set(away ? 1 : 0));
  }

  // --------------------------------------------------------------- calls

  #drawCalls(state) {
    const { ops } = this.program;
    const calls = state.calls.slice(-ARCS);
    const inside = ops[Math.min(state.pc, ops.length - 1)]?.block ?? -1;
    const key = calls.join() + "|" + inside + "|" + state.depth;
    if (key === this.arcKey) return;
    this.arcKey = key;
    for (const arc of [...this.arcs.children]) {
      arc.geometry.dispose();
      arc.removeFromParent();
    }
    this.arcText.visible = calls.length > 0;
    if (!calls.length) return;
    let from = inside >= 0 ? ops[this.program.blocks[inside][0]].top : ops[calls.at(-1) - 1].top;
    let high;
    [...calls].reverse().forEach((ret, k) => {
      const to = ops[ret - 1].top;
      const lift = 1.5 + 0.32 * k + from.distanceTo(to) * 0.18;
      const side = 0.25 + 0.12 * k; // keeps arcs over the same two tiles apart
      const mid = from.clone().lerp(to, 0.5).add(v3(0, lift * 1.9, side));
      const curve = new THREE.CubicBezierCurve3(from.clone(), from.clone().lerp(mid, 0.85).setX(from.x - 0.1), to.clone().lerp(mid, 0.85).setX(to.x + 0.1), to.clone());
      const arc = new THREE.Mesh(new THREE.TubeGeometry(curve, 40, Math.max(0.03, 0.075 - k * 0.004), 10), this.arcMaterial);
      const edge = new THREE.Mesh(arc.geometry, this.arcLine);
      arc.raycast = edge.raycast = () => {};
      arc.add(edge);
      this.arcs.add(arc);
      high = curve.getPoint(0.5);
      from = ops[this.program.blocks[ops[ret - 1].block]?.[0] ?? ret - 1].top;
    });
    this.arcText.set(state.depth === 1 ? "1 call waits" : `${state.depth} calls wait`, 0.42);
    this.arcText.position.copy(high).add(v3(0, 0.55, 0));
  }

  // --------------------------------------------------------------- state

  /** Drops everything that belongs to the last state. */
  forget() {
    for (const { box } of this.tower) box.free();
    this.tower = [];
    this.tape.forget();
    this.arcKey = "";
    this.state = undefined;
  }

  setMode(mode) {
    this.finish();
    this.mode = mode;
    for (const { box } of this.tower) box.write(box.value, mode);
    this.tape.setMode(mode);
    this.dirty = true;
  }

  /** Puts both views in this state. */
  show(state) {
    this.motion = undefined;
    this.state = state;
    this.ruler.visible = false;

    // The tower. A box that already shows the right value stays.
    this.floor = Math.max(0, state.sp - SHOWN);
    const low = state.sp - state.stack.length, keep = [];
    const have = new Map(this.tower.map((e) => [e.index, e]));
    for (let index = this.floor; index < state.sp; index++) {
      const value = state.stack[index - low];
      let entry = have.get(index);
      if (entry && JSON.stringify(entry.box.value) !== JSON.stringify(value)) entry.box.write(value, this.mode);
      if (entry) have.delete(index);
      else {
        entry = { box: new Box(value, this.mode), index };
        this.scene.add(entry.box);
      }
      entry.box.fade(1);
      entry.box.visible = true;
      this.#rest(entry, this.floor);
      keep.push(entry);
    }
    for (const e of this.tower) if (!keep.includes(e)) e.box.free();
    this.tower = keep;
    this.plateText.set(!state.sp ? "empty stack" : this.floor ? `${this.floor.toLocaleString("en")} more below` : "stack", 0.5);
    this.#makeRoom(Math.min(SHOWN, state.sp));

    this.tape.show(state);

    // The program pointer.
    this.pointer.position.copy(this.#spot(state.pc));
    this.#mark(state.pc);
    this.#hold(HELD);
    const { ops } = this.program, block = ops[state.pc]?.block ?? -1;
    this.#light(block, state.depth && block >= 0 ? 0.6 : 0);
    this.#drawCalls(state);
    this.dirty = true;
  }

  // ------------------------------------------------------------ movement

  /** Moves to the next state in `ms` milliseconds. */
  play(next, ms) {
    this.finish();
    const was = this.state, op = this.program.ops[was?.pc];
    if (!was || !op || !(ms > 0) || next.step !== was.step + 1) {
      this.show(next);
      return Promise.resolve();
    }
    const parts = this.#choreograph(was, next, op);
    return new Promise((done) => {
      this.motion = { start: performance.now(), ms, next, parts, done };
      this.#move(0);
    });
  }

  /** Ends a movement now. */
  finish() {
    const m = this.motion;
    if (!m) return;
    this.show(m.next);
    m.done();
  }

  #move(t) {
    for (const f of this.motion.parts) f(t);
    this.dirty = true;
  }

  /** A list of functions that place things for a moment t from 0 to 1. */
  #choreograph(was, next, op) {
    const kind = this.kinds[op.kind], ch = kind.ch, n = was.sp, left = n - kind.pops;
    const floor0 = this.floor, floor1 = Math.max(0, next.sp - SHOWN);
    const parts = [];
    const moving = new Set(); // boxes that something else places
    const DONE = 0.82;        // the values have arrived, and the pointer leaves

    // Boxes that come up from below the plate are made first.
    const low = next.sp - next.stack.length;
    for (let i = floor1; i < Math.min(floor0, left); i++) this.#newBox(next.stack[i - low], i);

    parts.push((t) => {
      const floor = lerp(floor0, floor1, smooth(part(t, 0.15, DONE)));
      this.now = floor;
      for (const e of this.tower) if (!moving.has(e)) this.#rest(e, floor);
    });
    const spot = (index) => this.#towerSpot(index, this.now);
    const box = (down) => this.#entry(n - 1 - down); // counted from the top
    const added = Array.from({ length: kind.pushes }, (_, i) => next.stack[next.stack.length - kind.pushes + i]);

    // The movements things are put together from. Each takes the time from a to b.
    const take = (e) => { if (e) moving.add(e); return e; };
    const add = (value, index) => {
      const e = take(this.#newBox(value, index));
      e.box.visible = false;
      return e;
    };
    const during = (a, b, f) => parts.push((t) => { if (t >= a) f(part(t, a, b)); });
    const popIn = (value, index, a, b) => {
      const e = add(value, index);
      during(a, b, (t) => {
        e.box.visible = true;
        e.box.position.copy(spot(index));
        e.box.scale.setScalar(Math.max(0.001, bounce(t)));
      });
      return e;
    };
    const liftOff = (e, a, b) => {
      if (!take(e)) return;
      const from = e.index;
      during(0, 1, () => { e.box.position.copy(spot(from)); });
      during(a, b, (t) => {
        e.box.position.y += 1.6 * smooth(t);
        e.box.scale.setScalar(Math.max(0.001, 1 - t * t));
      });
    };
    const fadeAway = (e, a, b) => {
      if (!take(e)) return;
      during(0, 1, () => { e.box.position.copy(spot(e.index)); });
      during(a, b, (t) => {
        e.box.fade(1 - t);
        e.box.position.x += 1.4 * t;
        e.box.visible = t < 1;
      });
    };
    const flyTo = (e, target, a, b, small = 0.35, high = 3, away = true) => {
      if (!take(e)) return;
      let from;
      during(0, 1, (t) => { if (t < a) e.box.position.copy(spot(e.index)); });
      during(a, b, (t) => {
        from ??= e.box.position.clone();
        if (away) this.#away(e.box, true);
        e.box.position.copy(hop(from, target(), smooth(t), high));
        e.box.scale.setScalar(lerp(1, small, t * t));
        e.box.visible = t < 1;
      });
    };
    const flyIn = (value, index, source, a, b) => {
      const e = add(value, index);
      let from;
      during(a, b, (t) => {
        from ??= source();
        e.box.visible = true;
        this.#away(e.box, t < 1);
        e.box.position.copy(hop(from, spot(index), smooth(t), 1.6));
        e.box.scale.setScalar(lerp(0.8, 1, smooth(t)));
      });
    };
    const merge = (value) => {
      const top = take(box(0)), under = take(box(1)), result = add(value, left);
      during(0, 0.45, (t) => {
        const s = smooth(t), middle = spot(left).lerp(spot(left + 1), 0.5);
        top.box.position.copy(spot(left + 1).lerp(middle, s));
        under?.box.position.copy(spot(left).lerp(middle, s));
        for (const e of [top, under]) if (e) {
          e.box.scale.set(lerp(1, 0.75, s), lerp(1, 0.85, s), lerp(1, 0.85, s));
          e.box.visible = t < 1;
        }
      });
      during(0.45, DONE, (t) => {
        result.box.visible = true;
        result.box.position.copy(spot(left).lerp(spot(left + 0.5), 1 - smooth(t)));
        result.box.scale.setScalar(lerp(0.55, 1, bounce(t)));
      });
    };
    const turn = (axis, turns, value, a, b, up = 0) => {
      const e = take(box(0));
      if (!e) return;
      let changed = false;
      during(0, 1, () => { e.box.position.copy(spot(left)); });
      during(a, b, (t) => {
        if (t >= 0.5 && !changed) changed = true, e.box.write(value, this.mode);
        const angle = turns * Math.PI * 2 * smooth(t) + (t < 0.5 ? 0 : Math.PI);
        e.box.rotation[axis] = t < 1 ? angle : 0;
        if (up) e.box.rotation.z = t < 1 ? Math.sin(t * Math.PI * 3) * 0.5 * (1 - t) : 0;
        e.box.position.y += up * 4 * t * (1 - t);
      });
      return e;
    };
    /** Two boxes meet end to end and become one. */
    const join = (first, last, value) => {
      const result = add(value, left), whole = first.box.width + last.box.width;
      [[first, -1], [last, 1]].forEach(([e, side]) => {
        const from = e.index;
        take(e);
        during(0, 0.5, (t) => {
          const end = spot(left);
          end.x += side * (whole / 2 - e.box.width / 2);
          e.box.position.copy(spot(from).lerp(end, smooth(t)));
          if (from > left) e.box.position.z += 2.4 * t * (1 - t);
          e.box.visible = t < 1;
        });
      });
      during(0.5, DONE, (t) => {
        result.box.visible = true;
        result.box.position.copy(spot(left));
        result.box.scale.set(lerp(whole / result.box.width, 1, bounce(t)), 1 + 0.12 * Math.sin(t * Math.PI), 1);
      });
    };
    /** A text is cut in two, and the first part lands on top. */
    const cut = (e, rest, first, a) => {
      take(e);
      const r = add(rest, left), f = add(first, left + 1);
      const whole = r.box.width + f.box.width;
      during(0, 1, () => { e.box.position.copy(spot(left)); });
      during(a, a + 0.24, (t) => {
        e.box.visible = false;
        r.box.visible = f.box.visible = true;
        const gap = 0.5 * smooth(t);
        r.box.position.copy(spot(left)).x += whole / 2 - r.box.width / 2 + gap;
        f.box.position.copy(spot(left)).x -= whole / 2 - f.box.width / 2 + gap;
      });
      let fr, ff;
      during(a + 0.24, DONE, (t) => {
        fr ??= r.box.position.clone();
        ff ??= f.box.position.clone();
        r.box.position.copy(fr).lerp(spot(left), smooth(t));
        f.box.position.copy(hop(ff, spot(left + 1), smooth(t), 0.9));
      });
    };

    const { tape } = this, rel = tape.rel(was.mp);
    const cell = () => this.#onTape(tape.spot(rel));
    const mark = () => this.#onTape(tape.pinSpot());
    const wasCell = tape.cells.get(rel) ?? "0";
    const newCell = next.cells.find(([i]) => BigInt(next.mp) + BigInt(i) === BigInt(was.mp))?.[1] ?? "0";
    const regrow = (a, b) => {
      let done = false;
      during(a, b, (t) => {
        const col = tape.columns.get(rel);
        if (!col) return;
        if (!done && (newCell !== "0" || t >= 1)) done = true, col.write(newCell, this.mode);
        col.stand(lerp(heightOf(wasCell), heightOf(newCell), bounce(t)));
        tape.mark(tape.at);
      });
    };
    const pulse = () => during(0.05, 0.7, (t) => {
      tape.columns.get(rel)?.stand(heightOf(wasCell) * (1 + 0.14 * Math.sin(t * Math.PI)));
      tape.mark(tape.at);
    });
    const output = () => this.#panelSpot("output"), map = () => this.#panelSpot("map");
    /** The middle of the platform a pointer names. */
    const platform = (value) => {
      const [open, close] = this.program.blocks[Number(value) - 1];
      return this.program.ops[open].top.clone().lerp(this.program.ops[close].top, 0.5);
    };
    const callBlock = (e) => {
      const b = Number(e?.box.value) - 1;
      if (!this.program.blocks[b]) return liftOff(e, 0.1, 0.7);
      flyTo(e, () => platform(b + 1), 0.05, 0.6, 0.3, 2.6, false);
      during(0.55, 1, (t) => this.#light(b, lerp(1, 0.35, t)));
    };

    switch (ch) {
    case "+": case "-": case "*": case "/": case "%": case "&": case "|": case "~": case "=": case "<": case ">":
      merge(added[0]);
      break;
    case "_": turn("x", 0.5, added[0], 0.05, DONE); break;
    case "!": turn("y", 0.5, added[0], 0.05, DONE); break;
    case "u": turn("x", 2.5, added[0], 0, DONE, 1.3); break;
    case "$": liftOff(box(0), 0.05, 0.75); break;
    case ":": case "o": {
      // The copy slides out of the front of the original and lands on top.
      const from = ch === ":" ? n - 1 : n - 2, e = add(added[0], n);
      during(0.03, DONE, (t) => {
        e.box.visible = true;
        const a = spot(from), b = spot(n), s = smooth(t);
        e.box.position.set(a.x, lerp(a.y, b.y, smooth(part(t, 0.25, 0.85))), a.z + 1.15 * Math.sin(Math.PI * s));
      });
      break;
    }
    case "z": case "r": {
      // The lowest one comes out to the front and up, the others move down.
      const count = ch === "z" ? 2 : 3;
      const es = Array.from({ length: count }, (_, i) => take(box(count - 1 - i)));
      if (es.every(Boolean)) {
        es.forEach((e, i) => {
          const to = i ? left + i - 1 : n - 1, from = left + i;
          during(0.03, DONE, (t) => {
            const s = smooth(t);
            e.box.position.copy(spot(from).lerp(spot(to), s));
            e.box.position.z += (i ? count === 2 ? -0.6 : 0 : 1.15) * Math.sin(Math.PI * s);
          });
          e.index = to;
        });
      }
      break;
    }
    case "g": flyIn(added[0], n, cell, 0.03, DONE); break;
    case "m": flyIn(added[0], n, mark, 0.03, DONE); break;
    case "s":
      flyTo(box(0), cell, 0.03, 0.6, 1);
      regrow(0.6, 0.95);
      break;
    case "t": case "j": flyTo(box(0), mark, 0.03, 0.5, 0.3); break;
    case "J": case ")": pulse(); break;
    case "x": {
      liftOff(box(0), 0, 0.4);
      if (!next.cleared) break;
      const from = tape.rel(next.cleared[0]), to = tape.rel(next.cleared[1]);
      const some = [...tape.columns].filter(([at]) => at >= from && at <= to).sort((a, b) => a[0] - b[0]);
      some.forEach(([, col], i) => {
        const high = col.high, a = 0.15 + 0.55 * i / some.length;
        during(a, a + 0.25, (t) => {
          if (t >= 1) col.write("0", this.mode);
          col.stand(t < 1 ? high * (1 - smooth(t)) : 0);
          tape.mark(tape.at);
        });
      });
      break;
    }
    case "R": case "K": case "D": {
      // A thread has the main tape out of sight.
      const at = tape.rel(box(0).box.value), there = was.threads || Math.abs(at - tape.middle) > 40 ? null : () => this.#onTape(tape.spot(at));
      if (ch === "R" && there) flyIn(added[0], left, there, 0.4, DONE);
      if (ch === "R" && !there) popIn(added[0], left, 0.4, DONE);
      if (ch !== "R" && there) flyTo(box(1), there, 0.2, 0.8, 1);
      if (ch !== "R" && !there) fadeAway(box(1), 0.2, 0.8);
      liftOff(box(0), 0, 0.4);
      break;
    }
    case "G": case "S": case "A": {
      // The key and the value go to the map, and what it has comes back.
      flyTo(box(0), map, 0.03, ch === "S" ? 0.8 : 0.5, 0.5);
      if (ch !== "G") flyTo(box(1), map, 0.03, ch === "S" ? 0.8 : 0.5, 0.5);
      if (added.length) flyIn(added[0], left, map, 0.5, DONE);
      break;
    }
    case "@": callBlock(box(0)); break;
    case "?":
      liftOff(box(1), 0, 0.4);
      if (box(1)?.box.value !== "0") callBlock(box(0));
      else fadeAway(box(0), 0.1, 0.7);
      break;
    case ";": {
      const yes = box(2)?.box.value !== "0";
      liftOff(box(2), 0, 0.4);
      fadeAway(box(yes ? 0 : 1), 0.1, 0.7);
      callBlock(box(yes ? 1 : 0));
      break;
    }
    case "]": liftOff(box(0), 0.05, 0.7); break;
    case ",": case "a":
      if (box(1)) ch === "," ? join(box(1), box(0), added[0]) : join(box(0), box(1), added[0]);
      break;
    case "l": {
      // A ruler runs along the box, which then turns into its length.
      const e = turn("y", 0.5, added[0], 0.5, DONE), width = e.box.width;
      this.ruler.visible = true;
      during(0, 1, (t) => {
        const s = Math.max(0.001, smooth(part(t, 0.03, 0.45))), at = spot(left);
        this.ruler.visible = t < 0.55;
        this.ruler.position.set(at.x, at.y + 0.62, at.z + 0.45);
        this.rulerBar.scale.set(width * s, 0.05, 0.05);
        this.rulerBar.position.x = (s - 1) * width / 2;
        this.rulerEnds.forEach((end, i) => {
          end.scale.set(0.06, 0.34, 0.06);
          end.position.x = -width / 2 + (i ? width * s : 0);
        });
      });
      break;
    }
    case "i":
      turn("x", 0.5, added[0], 0, 0.5);
      popIn(added[1], n, 0.45, DONE).box.tint(added[1] === "1" ? VALUE.yes : VALUE.no);
      break;
    case "b": cut(box(0), added[0], added[1], 0.05); break;
    case "k": case "h":
      liftOff(box(0), 0, 0.3);
      if (box(1)) cut(box(1), added[0], added[1], 0.2);
      break;
    case "w": case "p": flyTo(box(0), output, 0.03, DONE); break;
    case "f":
      liftOff(box(0), 0, 0.35);
      flyTo(box(1), output, 0.15, DONE);
      break;
    case "W": case "P": {
      const e = add(wasCell, n);
      flyTo(e, output, 0.03, DONE);
      parts.push((t) => { if (t <= 0.03) this.#away(e.box, true), e.box.position.copy(cell()), e.box.visible = true; });
      break;
    }
    case "C": case "N": regrow(0.1, DONE); break;
    default:
      added.forEach((value, i) => popIn(value, left + i, 0.03, DONE));
    }

    // MP, and the tape under it if MP would leave the view.
    const to = tape.rel(next.mp), middle0 = tape.middle, middle1 = tape.middleFor(to);
    if (to !== rel && Math.abs(to - middle0) <= 60) {
      during(0.3, 0.95, (t) => {
        const s = smooth(t);
        tape.middle = lerp(middle0, middle1, s);
        tape.place();
        tape.mark(lerp(rel, to, s));
      });
    }

    // The key goes down and comes back up.
    during(0, 0.4, (t) => { if (this.here === was.pc) this.#hold(HELD + 0.09 * Math.sin(Math.PI * t)); });

    // The program pointer slides to the next tile, or arcs to one farther off.
    const from = this.#spot(was.pc), goal = this.#spot(next.pc);
    const far = next.pc !== was.pc + 1 ? 1.4 + from.distanceTo(goal) * 0.22 : Math.abs(from.z - goal.z) > 0.1 ? 0.6 : 0;
    during(0.55, 1, (t) => {
      this.pointer.position.copy(hop(from, goal, smooth(t), far));
      if (t > 0.5) this.#mark(next.pc), this.#hold(HELD * part(t, 0.5, 1));
    });
    return parts;
  }

  /** A place on the tape, as a place in the view of the program. */
  #onTape(at) {
    const { tape } = this;
    if (tape.seen) return this.fromCanvas(tape.toCanvas(at));
    return this.fromCanvas({ x: this.rect.x + this.rect.w / 2, y: this.rect.y + this.rect.h + 30, unit: this.unitAt(this.camera.position.distanceTo(this.towerAt)) });
  }

  /** Another panel, as a place in the view of the program. */
  #panelSpot(id) {
    const r = this.canvas.getBoundingClientRect(), p = this.placeOf(id);
    return this.fromCanvas({
      x: clamp(p.x - r.left, -40, r.width + 40), y: clamp(p.y - r.top, -40, r.height + 40),
      unit: this.unitAt(this.camera.position.distanceTo(this.towerAt)),
    });
  }

  // -------------------------------------------------------------- camera

  #overall() {
    const { size, towerAt } = this;
    return this.fit(new THREE.Box3(
      v3(-size.x - 0.4, 0, Math.min(-size.z, towerAt.z - 1.6)),
      v3(towerAt.x + 2.3, this.room, Math.max(size.z, towerAt.z + 3.1))), BACK);
  }

  /** Looks at the whole program and the tower. */
  overview() {
    this.moved = false;
    this.goal = undefined;
    if (!this.size || !this.seen) return;
    const { position, target } = this.#overall();
    this.camera.position.copy(position);
    this.controls.target.copy(target);
    this.controls.update();
    this.dirty = true;
  }

  /** Steps back when the tower grows out of the view. It comes closer again
   *  only with the next program or a restart, so that the view stands still. */
  #makeRoom(boxes) {
    const room = [2, 4, 7, SHOWN].find((n) => boxes <= n) * PITCH + 1.5;
    if (room <= this.room) return;
    this.room = room;
    if (this.moved || this.follow || !this.seen) return;
    if (this.calm) this.overview();
    else this.goal = this.#overall();
  }

  setFollow(on) {
    this.follow = on;
    this.goal = undefined;
    if (on && this.program) {
      // Closer, from the same direction.
      const far = 4.2 / Math.tan(this.camera.fov * Math.PI / 360);
      const from = this.camera.position.clone().sub(this.controls.target).setLength(far);
      this.controls.target.copy(this.pointer.position);
      this.camera.position.copy(this.pointer.position).add(from);
      this.controls.update();
    } else if (!on) this.overview();
  }

  /** Reads where the views are on the page now. */
  #measure() {
    const r = this.canvas.getBoundingClientRect();
    if (r.width !== this.width || r.height !== this.height) {
      this.width = r.width;
      this.height = r.height;
      if (r.width && r.height) this.renderer.setSize(r.width, r.height, false);
      this.dirty = true;
    }
    const mine = this.measure(r), tapes = this.tape.measure(r);
    if (mine.sized && !this.moved && !this.follow) this.overview();
    if (tapes.sized) this.tape.refit();
    if (mine.sized || mine.moved || tapes.sized || tapes.moved) this.dirty = true;
  }

  /** Called for every frame. */
  frame(now) {
    const passed = Math.min(now - (this.last ?? now), 1000);
    this.last = now;
    this.#measure();
    const m = this.motion;
    if (m) {
      const t = (now - m.start) / m.ms;
      if (t >= 1) this.finish();
      else this.#move(Math.max(0, t));
    }
    if (this.follow && this.program) {
      const gap = this.pointer.position.clone().sub(this.controls.target);
      if (gap.length() > 0.02) {
        gap.multiplyScalar(this.calm ? 1 : 1 - Math.exp(-passed / 120));
        this.controls.target.add(gap);
        this.camera.position.add(gap);
        this.controls.update();
      }
    } else if (this.goal) {
      const { position, target } = this.goal, near = 1 - Math.exp(-passed / 160);
      this.camera.position.lerp(position, near);
      this.controls.target.lerp(target, near);
      this.controls.update();
      if (this.camera.position.distanceTo(position) < 0.02) this.goal = undefined;
      this.dirty = true;
    }
    if (this.dirty) this.draw();
  }

  draw() {
    this.dirty = false;
    const { renderer, width, height } = this;
    if (!width || !height) return;
    this.arcText.quaternion.copy(this.camera.quaternion);
    renderer.setViewport(0, 0, width, height);
    renderer.setScissor(0, 0, width, height);
    renderer.clear();
    // A panel that is being moved lies on top of the others.
    for (const view of this.front === "program" ? [this.tape, this] : [this, this.tape]) {
      if (!view.seen) continue;
      const { x, y, w, h } = view.rect;
      renderer.setScissor(x, height - y - h, w, h);
      renderer.clear();
      View.prototype.draw.call(view, renderer, height);
    }
    if (this.tower.some((e) => e.box.away && e.box.visible)) this.drawFlying(renderer, width, height);
  }

  /** What is at this place on the page: {op}, {index} or {cell}. */
  pick(x, y) {
    if (this.tape.has(x, y)) {
      this.tape.aim(this.ray, x, y);
      const [hit] = this.ray.intersectObject(this.tape.row, true), { column } = hit?.object.userData ?? {};
      return column ? { cell: String(this.tape.origin + BigInt(column.rel)), value: column.value } : null;
    }
    if (!this.has(x, y)) return null;
    this.aim(this.ray, x, y);
    const [hit] = this.ray.intersectObjects([...this.tower.map((e) => e.box.body), ...(this.targets ? [this.targets] : [])], true);
    if (!hit) return null;
    if (hit.object === this.targets) return { op: hit.instanceId };
    const { box } = hit.object.userData;
    return { index: this.tower.find((e) => e.box === box).index, value: box.value };
  }
}
