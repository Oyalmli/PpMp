// The scene: the code as a floor of tiles, the stack as a tower and the
// memory as a row of columns.
//
// `show` puts the scene in a state at once. `play` moves it from the state it
// is in to the next one. A movement only decides how the parts get there:
// when it ends, or is cut short, `show` puts everything where it belongs.
import * as THREE from "three";
import { OrbitControls } from "three/examples/jsm/controls/OrbitControls.js";
import { RoundedBoxGeometry } from "three/examples/jsm/geometries/RoundedBoxGeometry.js";
import { Text3, textMaterial, quad, GLYPH } from "./text3d.js";
import { digits, isNegative, label } from "./values.js";

const COLOR = {
  night: 0x10171b, ground: 0x131c21, tile: 0x435963, tileHere: 0x7a5312,
  platform: 0x24424a, platformOn: 0xffb648, ink: 0xe4ecec, dim: 0x8ba0a6,
  box: 0xece6d8, boxInk: 0x1a2226, column: 0x79b3aa, below: 0xd0906e, rail: 0x466069,
  pointer: 0xffb648, marker: 0x74e6d4, stop: 0xe5484d, yes: 0x7fce8c, no: 0xf08a80, call: 0xc3a6ff,
};

const PITCH = 0.92;     // from one box in the tower to the next
const SHOWN = 10;       // boxes in the tower
const CELL = 1.75;      // from one column to the next
const HALF = 9;         // columns on each side of the middle
const RAIL_Y = 3.1;     // how high the row of memory is
const ARCS = 12;        // waiting calls drawn
const LINE = 1.12;      // from one source line to the next, in tiles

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
  if (!boxShapes.has(key)) boxShapes.set(key, new RoundedBoxGeometry(key / 8, 0.8, 0.9, 3, 0.1));
  return boxShapes.get(key);
}

/** A value: a box with its number or text on the front and the back. */
class Box extends THREE.Group {
  constructor(value, mode) {
    super();
    this.material = new THREE.MeshStandardMaterial({ color: COLOR.box, roughness: 0.62, transparent: false });
    this.ink = textMaterial(COLOR.boxInk);
    this.body = new THREE.Mesh(boxShape(1), this.material);
    this.body.castShadow = this.body.receiveShadow = true;
    this.body.userData.box = this;
    this.front = new Text3(this.ink);
    this.front.position.z = 0.46;
    this.back = new THREE.Mesh(this.front.geometry, this.ink);
    this.back.raycast = () => {};
    this.back.renderOrder = 2;
    this.back.frustumCulled = false;
    this.back.position.z = -0.46;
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
    this.body.geometry = boxShape(this.width);
    this.front.set(text, 0.52, this.width - 0.3);
  }

  tint(color) { this.material.color.set(color); }

  fade(opacity) {
    this.material.transparent = opacity < 1;
    this.material.opacity = this.ink.opacity = opacity;
  }

  free() {
    this.removeFromParent();
    this.material.dispose();
    this.ink.dispose();
    this.front.geometry.dispose();
  }
}

const heightOf = (v) => {
  if (v === "0") return 0.08;
  const h = 0.5 + 0.45 * Math.log2(1 + digits(v));
  return isNegative(v) ? -Math.min(h, 2.5) : Math.min(h, 5.5);
};

const unitBox = new THREE.BoxGeometry(1, 1, 1);

/** A cell of the memory. Its height grows with the number of digits. */
class Column extends THREE.Group {
  constructor(inks) {
    super();
    this.body = new THREE.Mesh(unitBox, new THREE.MeshStandardMaterial({ color: COLOR.column, roughness: 0.7 }));
    this.body.castShadow = this.body.receiveShadow = true;
    this.body.userData.column = this;
    this.name3 = new Text3(inks.dim);
    this.front = new Text3(inks.dark);
    this.back = new THREE.Mesh(this.front.geometry, inks.dark);
    this.back.rotation.y = Math.PI;
    this.back.raycast = () => {};
    this.back.renderOrder = 2;
    this.back.frustumCulled = false;
    this.add(this.body, this.name3, this.front, this.back);
  }

  write(value, mode) {
    if (value === this.value && mode === this.mode) return;
    this.value = value;
    this.mode = mode;
    this.front.visible = this.back.visible = value !== "0";
    if (value !== "0") this.front.set(label(value, mode, 7), 0.62, 1.32);
    this.body.material.color.set(value === "0" ? COLOR.rail : isNegative(value) ? COLOR.below : COLOR.column);
    this.stand(heightOf(value));
  }

  stand(h) {
    this.high = h;
    const size = Math.max(Math.abs(h), 0.02);
    this.body.scale.set(1.42, size, 0.95);
    this.body.position.y = h / 2;
    for (const [face, z] of [[this.front, 0.485], [this.back, -0.485]]) {
      face.position.set(0, h / 2, z);
      face.scale.setScalar(clamp(size / 0.6, 0.01, 1));
    }
    this.name3.position.set(0, h < 0 ? 0.36 : -0.36, 0.5);
  }

  free() {
    this.removeFromParent();
    this.body.material.dispose();
    this.front.geometry.dispose();
    this.name3.geometry.dispose();
  }
}

export class Scene {
  /** outputAt() gives the middle of the output panel in page coordinates. */
  constructor(canvas, kinds, outputAt) {
    this.canvas = canvas;
    this.kinds = kinds;
    this.outputAt = outputAt;
    this.mode = "auto";
    this.follow = false;
    this.breaks = new Set();
    this.dirty = true;

    this.renderer = new THREE.WebGLRenderer({ canvas, antialias: true });
    this.renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
    this.renderer.shadowMap.enabled = true;
    this.renderer.shadowMap.type = THREE.PCFShadowMap;

    const scene = this.scene = new THREE.Scene();
    scene.background = new THREE.Color(COLOR.night);
    scene.fog = new THREE.Fog(COLOR.night, 60, 150);
    this.camera = new THREE.PerspectiveCamera(38, 1, 0.1, 400);
    this.controls = new OrbitControls(this.camera, canvas);
    this.controls.maxPolarAngle = Math.PI * 0.495;
    this.controls.minDistance = 4;
    this.controls.maxDistance = 120;
    this.controls.addEventListener("change", () => { this.dirty = true; });

    scene.add(new THREE.HemisphereLight(0xdcebf0, 0x2a3a42, 1.8));
    const sun = this.sun = new THREE.DirectionalLight(0xfff1dc, 2.6);
    sun.position.set(-14, 30, 22);
    sun.castShadow = true;
    sun.shadow.mapSize.set(2048, 2048);
    sun.shadow.bias = -0.0004;
    sun.shadow.normalBias = 0.03;
    Object.assign(sun.shadow.camera, { left: -32, right: 32, top: 28, bottom: -28, near: 1, far: 90 });
    scene.add(sun);

    const ground = new THREE.Mesh(new THREE.PlaneGeometry(600, 600), new THREE.MeshStandardMaterial({ color: COLOR.ground, roughness: 1 }));
    ground.rotation.x = -Math.PI / 2;
    ground.position.y = -0.02;
    ground.receiveShadow = true;
    ground.raycast = () => {};
    scene.add(ground);

    this.inks = { dim: textMaterial(COLOR.dim), dark: textMaterial(COLOR.boxInk), light: textMaterial(COLOR.ink) };
    this.code = new THREE.Group();
    scene.add(this.code);

    // The program pointer.
    this.pointer = new THREE.Group();
    const gem = new THREE.Mesh(new THREE.OctahedronGeometry(0.24), new THREE.MeshBasicMaterial({ color: COLOR.pointer }));
    gem.scale.y = 1.5;
    this.pointer.add(gem, new THREE.PointLight(COLOR.pointer, 5, 7, 1.8));
    scene.add(this.pointer);

    // The tower stands on a plate that says how much is below it.
    const plate = this.plate = new THREE.Group();
    const slab = new THREE.Mesh(new THREE.CylinderGeometry(2.6, 2.8, 0.3, 48), new THREE.MeshStandardMaterial({ color: COLOR.rail, roughness: 0.8 }));
    slab.position.y = 0.15;
    slab.receiveShadow = slab.castShadow = true;
    slab.raycast = () => {};
    this.plateText = new Text3(this.inks.light, 40);
    this.plateText.position.set(0, 0.36, 3.3);
    this.plateText.rotation.x = -0.9;
    plate.add(slab, this.plateText);
    scene.add(plate);
    this.tower = []; // {box, index}

    // The memory.
    const row = this.row = new THREE.Group();
    const rail = new THREE.Mesh(unitBox, new THREE.MeshStandardMaterial({ color: COLOR.rail, roughness: 0.8 }));
    rail.scale.set((2 * HALF + 1) * CELL, 0.12, 1.1);
    rail.position.y = -0.06;
    rail.castShadow = rail.receiveShadow = true;
    rail.raycast = () => {};
    row.add(rail);
    this.columns = new Map(); // by position after `origin`
    this.origin = 0n;
    this.middle = 0;          // the position in the middle of the row
    this.cells = new Map();
    this.marker = new THREE.Group();
    const arrow = this.arrow = new THREE.Mesh(new THREE.ConeGeometry(0.34, 0.7, 4), new THREE.MeshStandardMaterial({ color: COLOR.marker, emissive: COLOR.marker, emissiveIntensity: 0.45, flatShading: true }));
    arrow.position.set(0, -0.98, 0.55);
    arrow.castShadow = true;
    const mp = this.markerText = new Text3(textMaterial(COLOR.marker));
    mp.set("MP", 0.44);
    this.marker.add(arrow, mp);
    row.add(this.marker);
    scene.add(row);

    // Arcs back to the calls that wait.
    this.arcs = new THREE.Group();
    this.arcMaterial = new THREE.MeshBasicMaterial({ color: COLOR.call });
    this.arcText = new Text3(textMaterial(COLOR.call));
    scene.add(this.arcs, this.arcText);
    this.arcKey = "";

    this.ruler = new THREE.Group();
    const inkBar = new THREE.MeshBasicMaterial({ color: COLOR.pointer });
    this.rulerBar = new THREE.Mesh(unitBox, inkBar);
    this.rulerEnds = [new THREE.Mesh(unitBox, inkBar), new THREE.Mesh(unitBox, inkBar)];
    this.ruler.add(this.rulerBar, ...this.rulerEnds);
    this.ruler.visible = false;
    scene.add(this.ruler);

    this.ray = new THREE.Raycaster();
    this.resize();
  }

  // ---------------------------------------------------------------- code

  /** Builds the floor for a program. */
  setProgram(program, source) {
    this.finish();
    this.program = program;
    const { ops, blocks } = program;
    const bytes = new TextEncoder().encode(source), decode = new TextDecoder();
    for (const child of [...this.code.children]) {
      child.geometry.dispose();
      child.material.dispose();
      child.dispose?.();
      child.removeFromParent();
    }

    // Where every tile is, in tiles.
    let maxLine = 1, maxCol = 8;
    for (const op of ops) {
      op.text = decode.decode(bytes.subarray(op.start, op.start + op.len)).split("\n")[0];
      op.wide = Math.max(1, [...op.text].length);
      op.level = 0;
      op.block = -1;
      maxLine = Math.max(maxLine, op.line);
      maxCol = Math.max(maxCol, op.col - 1 + op.wide);
    }
    blocks.forEach(([open, close], b) => {
      for (let i = open; i <= close; i++) ops[i].level++, ops[i].block = b;
    });
    const deepest = ops.reduce((m, op) => Math.max(m, op.level), 0);
    const step = Math.min(0.42, 3 / Math.max(1, deepest));
    const scale = clamp(Math.min(1.3, 25 / maxCol, 13 / (maxLine * LINE)), 0.3, 1.3);
    const place = (op) => v3(op.col - 1 + op.wide / 2 - maxCol / 2, op.level * step, (op.line - (maxLine + 1) / 2) * LINE);
    this.code.scale.setScalar(scale);
    this.size = { x: maxCol * scale / 2, z: maxLine * LINE * scale / 2 };

    // One mesh holds all tiles, one all platforms and one all characters.
    const m = new THREE.Matrix4(), none = new THREE.Quaternion();
    const tiles = this.tiles = new THREE.InstancedMesh(unitBox.clone(), new THREE.MeshStandardMaterial({ roughness: 0.75 }), Math.max(1, ops.length));
    tiles.count = ops.length;
    ops.forEach((op, i) => {
      op.at = place(op);
      m.compose(v3(op.at.x, op.at.y + 0.1, op.at.z), none, v3(op.wide - 0.1, 0.2, 0.92));
      tiles.setMatrixAt(i, m);
      tiles.setColorAt(i, new THREE.Color(COLOR.tile));
    });
    this.code.updateMatrixWorld(true);
    for (const op of ops) op.top = this.code.localToWorld(v3(op.at.x, op.at.y + 0.2, op.at.z));

    const slabs = [];
    blocks.forEach(([open, close], b) => {
      const lines = new Map();
      for (let i = open; i <= close; i++) {
        const op = ops[i], x0 = op.col - 1 - maxCol / 2, x1 = x0 + op.wide;
        const span = lines.get(op.line) ?? [x0, x1];
        lines.set(op.line, [Math.min(span[0], x0), Math.max(span[1], x1)]);
      }
      const level = ops[open].level;
      for (const [line, [x0, x1]] of lines) slabs.push({ b, level, x0, x1, z: (line - (maxLine + 1) / 2) * LINE });
    });
    const platforms = this.platforms = new THREE.InstancedMesh(unitBox.clone(), new THREE.MeshStandardMaterial({ roughness: 0.85 }), Math.max(1, slabs.length));
    platforms.count = slabs.length;
    slabs.forEach((s, i) => {
      const pad = Math.max(0.01, 0.1 - s.level * 0.02);
      m.compose(v3((s.x0 + s.x1) / 2, (s.level - 0.5) * step, s.z), none, v3(s.x1 - s.x0 + pad * 2, step, LINE + pad));
      platforms.setMatrixAt(i, m);
    });
    platforms.raycast = () => {};
    this.slabs = slabs;
    this.lit = undefined;

    const glyphs = ops.reduce((n, op) => n + op.wide, 0);
    const pos = new Float32Array(glyphs * 18), uv = new Float32Array(glyphs * 12);
    let at = 0;
    for (const op of ops) {
      let x = op.at.x - op.wide / 2;
      const h = 0.8, w = h * GLYPH;
      for (const ch of op.text) {
        quad(pos, uv, at++, ch, x + 0.5 - w / 2, -op.at.z - h / 2, w, h, op.at.y + 0.215, true);
        x++;
      }
    }
    const shape = new THREE.BufferGeometry();
    shape.setAttribute("position", new THREE.BufferAttribute(pos, 3));
    shape.setAttribute("uv", new THREE.BufferAttribute(uv, 2));
    const writing = new THREE.Mesh(shape, textMaterial(COLOR.ink));
    writing.raycast = () => {};
    writing.renderOrder = 1;

    const stops = this.stops = new THREE.InstancedMesh(new THREE.CylinderGeometry(0.2, 0.2, 0.09, 8), new THREE.MeshStandardMaterial({ color: COLOR.stop, emissive: COLOR.stop, emissiveIntensity: 0.35 }), Math.max(1, ops.length));
    stops.raycast = () => {};
    stops.castShadow = true;
    for (const mesh of [tiles, platforms]) mesh.castShadow = mesh.receiveShadow = true;
    this.code.add(platforms, tiles, writing, stops);

    this.here = undefined;
    this.towerAt = v3(Math.max(this.size.x, 7.4) - 1.7, 0.3, -this.size.z - 3.3);
    this.plate.position.set(this.towerAt.x, 0, this.towerAt.z);
    this.row.position.set(this.towerAt.x - 7.6, RAIL_Y, -this.size.z - 6.6);
    this.setBreaks(this.breaks);
    this.forget();
  }

  setBreaks(ops) {
    this.breaks = ops;
    if (!this.program) return;
    const m = new THREE.Matrix4();
    const standing = new THREE.Quaternion().setFromEuler(new THREE.Euler(Math.PI / 2, Math.PI / 8, 0));
    let n = 0;
    for (const i of ops) {
      const op = this.program.ops[i];
      if (!op) continue;
      this.stops.setMatrixAt(n++, m.compose(v3(op.at.x - op.wide / 2 + 0.2, op.at.y + 0.42, op.at.z - 0.36), standing, v3(1.1, 1, 1.1)));
    }
    this.stops.count = n;
    this.stops.instanceMatrix.needsUpdate = true;
    this.dirty = true;
  }

  /** Where the program pointer is for an operation, also after the last. */
  #spot(pc) {
    const { ops } = this.program;
    const op = ops[Math.min(pc, ops.length - 1)];
    if (!op) return v3(0, 0.9, 0);
    const p = op.top.clone();
    if (pc >= ops.length) p.x += (op.wide / 2 + 0.8) * this.code.scale.x;
    p.y += 0.62;
    return p;
  }

  #mark(pc) {
    if (this.here === pc) return;
    const color = new THREE.Color(), n = this.program.ops.length;
    if (this.here < n) this.tiles.setColorAt(this.here, color.set(COLOR.tile));
    if (pc < n) this.tiles.setColorAt(pc, color.set(COLOR.tileHere));
    if (this.tiles.instanceColor) this.tiles.instanceColor.needsUpdate = true;
    this.here = pc;
  }

  /** Lights the platform of a block: `glow` is 0 to 1. */
  #light(block, glow) {
    const key = `${block} ${glow.toFixed(2)}`;
    if (this.lit === key) return;
    this.lit = key;
    const off = new THREE.Color(COLOR.platform), on = new THREE.Color(COLOR.platformOn), c = new THREE.Color();
    this.slabs.forEach((s, i) => {
      c.copy(off).multiplyScalar(0.8 + 0.28 * s.level);
      this.platforms.setColorAt(i, s.b === block ? c.lerp(on, glow * 0.75) : c);
    });
    if (this.platforms.instanceColor) this.platforms.instanceColor.needsUpdate = true;
  }

  // --------------------------------------------------------------- tower

  #towerSpot(index, floor = this.floor) {
    return v3(this.towerAt.x, this.towerAt.y + 0.42 + (index - floor) * PITCH, this.towerAt.z);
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
    box.position.copy(this.#towerSpot(index, floor));
    box.rotation.set(0, 0, 0);
    // Boxes that go below the plate or come from there shrink at its edge.
    box.scale.setScalar(clamp(index - floor + 1, 0.001, 1));
  }

  // -------------------------------------------------------------- memory

  #rel(pos) { return Number(BigInt(pos) - this.origin); }
  #cellX(rel) { return (rel - this.middle) * CELL; }
  #cellSpot(rel) { return this.row.localToWorld(v3(this.#cellX(rel), 0, 0)); }

  /** Makes sure that the columns that can be seen exist, and only those. */
  #placeColumns() {
    const from = Math.ceil(this.middle - HALF - 0.5), to = Math.floor(this.middle + HALF + 0.5);
    for (const [rel, col] of this.columns) {
      if (rel >= from && rel <= to) continue;
      this.columns.delete(rel);
      (this.spare ??= []).push(col);
      col.visible = false;
    }
    for (let rel = from; rel <= to; rel++) {
      let col = this.columns.get(rel);
      if (!col) {
        col = this.spare?.pop() ?? new Column(this.inks);
        col.visible = true;
        col.rel = rel;
        col.named = undefined;
        this.columns.set(rel, col);
        this.row.add(col);
        col.write(this.cells.get(rel) ?? "0", this.mode);
      }
      const name = String(this.origin + BigInt(rel));
      if (col.named !== name) col.name3.set(col.named = name, 0.44, 1.6);
      const x = this.#cellX(rel);
      col.position.x = x;
      col.scale.setScalar(clamp(HALF + 0.5 - Math.abs(rel - this.middle), 0.001, 1));
    }
  }

  /** The middle of the row that keeps position `rel` in sight. */
  #middleFor(rel) {
    const slack = 3; // farther to the right it would be behind the tower
    return clamp(this.middle, rel - slack, rel + slack);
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
      const arc = new THREE.Mesh(new THREE.TubeGeometry(curve, 40, Math.max(0.018, 0.05 - k * 0.003), 5), this.arcMaterial);
      arc.raycast = () => {};
      this.arcs.add(arc);
      high = curve.getPoint(0.5);
      from = ops[this.program.blocks[ops[ret - 1].block]?.[0] ?? ret - 1].top;
    });
    this.arcText.set(state.depth === 1 ? "1 call waits" : `${state.depth} calls wait`, 0.42);
    this.arcText.position.copy(high).add(v3(0, 0.4, 0));
  }

  // --------------------------------------------------------------- state

  /** Drops everything that belongs to the last state. */
  forget() {
    for (const { box } of this.tower) box.free();
    this.tower = [];
    this.origin = 0n;
    this.middle = 0;
    this.cells.clear();
    this.arcKey = "";
    this.state = undefined;
  }

  setMode(mode) {
    this.finish();
    this.mode = mode;
    for (const { box } of this.tower) box.write(box.value, mode);
    for (const col of this.columns.values()) col.write(col.value, mode);
    this.dirty = true;
  }

  /** Puts the scene in this state. */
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
      if (entry && JSON.stringify(entry.box.value) !== JSON.stringify(value)) {
        entry.box.write(value, this.mode);
        entry.box.tint(COLOR.box);
      }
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
    this.plateText.set(!state.sp ? "stack: empty" : this.floor ? `${this.floor} more below` : `stack: ${state.sp}`, 0.5);

    // The memory.
    let rel = this.#rel(state.mp);
    if (Math.abs(rel - this.middle) > 60 || Math.abs(rel) > 1e6) {
      this.origin = BigInt(state.mp);
      this.middle = rel = 0;
      for (const col of this.columns.values()) col.visible = false;
      this.spare = [...(this.spare ?? []), ...this.columns.values()];
      this.columns.clear();
    }
    this.cells = new Map(state.cells.map(([i, v]) => [rel + i, v]));
    this.middle = this.#middleFor(rel);
    this.#placeColumns();
    for (const [at, col] of this.columns) {
      col.write(this.cells.get(at) ?? "0", this.mode);
      col.stand(heightOf(col.value));
    }
    this.marker.position.set(this.#cellX(rel), 0, 0);
    // It points from below, or from above to a cell that hangs down.
    const above = isNegative(this.cells.get(rel) ?? "0");
    this.arrow.rotation.x = above ? Math.PI : 0;
    this.arrow.position.y = above ? 0.95 : -0.98;
    this.markerText.position.set(0, above ? 1.65 : -1.72, 0.75);

    // The program pointer.
    this.pointer.position.copy(this.#spot(state.pc));
    this.#mark(state.pc);
    const { ops } = this.program, block = ops[state.pc]?.block ?? -1;
    this.#light(block, state.depth && block >= 0 ? 0.35 : 0);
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
    const flyTo = (e, target, a, b, small = 0.35, high = 3) => {
      if (!take(e)) return;
      let from;
      during(0, 1, (t) => { if (t < a) e.box.position.copy(spot(e.index)); });
      during(a, b, (t) => {
        from ??= e.box.position.clone();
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
        e.box.position.copy(hop(from, spot(index), smooth(t), 2.4));
        e.box.scale.setScalar(lerp(0.5, 1, smooth(t)));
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

    const rel = this.#rel(was.mp);
    const cell = () => {
      const p = this.#cellSpot(rel);
      p.y += (this.columns.get(rel)?.high ?? 0) / 2;
      p.z += 0.6;
      return p;
    };
    const wasCell = this.cells.get(rel) ?? "0";
    const newCell = next.cells.find(([i]) => BigInt(next.mp) + BigInt(i) === BigInt(was.mp))?.[1] ?? "0";
    const regrow = (a, b) => {
      let done = false;
      during(a, b, (t) => {
        const col = this.columns.get(rel);
        if (!col) return;
        if (!done) done = true, col.write(newCell, this.mode);
        col.stand(lerp(heightOf(wasCell), heightOf(newCell), bounce(t)));
      });
    };
    const pulse = () => during(0.05, 0.7, (t) => {
      this.columns.get(rel)?.stand(heightOf(wasCell) * (1 + 0.14 * Math.sin(t * Math.PI)));
    });
    const output = () => this.#outputSpot();
    /** The middle of the platform a pointer names. */
    const platform = (value) => {
      const [open, close] = this.program.blocks[Number(value) - 1];
      return this.program.ops[open].top.clone().lerp(this.program.ops[close].top, 0.5);
    };
    const callBlock = (e) => {
      const b = Number(e?.box.value) - 1;
      if (!this.program.blocks[b]) return liftOff(e, 0.1, 0.7);
      flyTo(e, () => platform(b + 1), 0.05, 0.6, 0.3, 2.6);
      during(0.55, 1, (t) => this.#light(b, lerp(1, 0.35, t)));
    };

    switch (ch) {
    case "+": case "-": case "*": case "/": case "%": case "~": case "=": case "<": case ">":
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
    case "m": flyIn(added[0], n, () => this.#markerSpot(), 0.03, DONE); break;
    case "s":
      flyTo(box(0), cell, 0.03, 0.6, 0.8);
      regrow(0.6, 0.95);
      break;
    case "t": case "j": flyTo(box(0), () => this.#markerSpot(), 0.03, 0.5, 0.3); break;
    case "J": case ")": pulse(); break;
    case "x": {
      liftOff(box(0), 0, 0.4);
      if (!next.cleared) break;
      const from = this.#rel(next.cleared[0]), to = this.#rel(next.cleared[1]);
      const some = [...this.columns].filter(([at]) => at >= from && at <= to).sort((a, b) => a[0] - b[0]);
      some.forEach(([, col], i) => {
        const high = col.high, a = 0.15 + 0.55 * i / some.length;
        during(a, a + 0.25, (t) => {
          if (t >= 1) col.write("0", this.mode);
          col.stand(t < 1 ? high * (1 - smooth(t)) + 0.02 : heightOf("0"));
        });
      });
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
    case "&": case "a":
      if (box(1)) ch === "&" ? join(box(1), box(0), added[0]) : join(box(0), box(1), added[0]);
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
      popIn(added[1], n, 0.45, DONE).box.tint(added[1] === "1" ? COLOR.yes : COLOR.no);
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
      parts.push((t) => { if (t <= 0.03) e.box.position.copy(cell()), e.box.visible = true; });
      break;
    }
    case "C": case "N": regrow(0.1, DONE); break;
    default:
      added.forEach((value, i) => popIn(value, left + i, 0.03, DONE));
    }

    // The memory pointer, and the row if the pointer would leave it.
    const to = this.#rel(next.mp), middle0 = this.middle, middle1 = this.#middleFor(to);
    if (to !== rel && Math.abs(to - middle0) <= 60) {
      during(0.3, 0.95, (t) => {
        const s = smooth(t);
        this.middle = lerp(middle0, middle1, s);
        this.#placeColumns();
        this.marker.position.x = this.#cellX(lerp(rel, to, s));
      });
    }

    // The program pointer slides to the next tile, or arcs to one farther off.
    const from = this.#spot(was.pc), goal = this.#spot(next.pc);
    const far = next.pc !== was.pc + 1 ? 1.4 + from.distanceTo(goal) * 0.22 : Math.abs(from.z - goal.z) > 0.1 ? 0.6 : 0;
    during(0.55, 1, (t) => {
      this.pointer.position.copy(hop(from, goal, smooth(t), far));
      if (t > 0.5) this.#mark(next.pc);
    });
    return parts;
  }

  #markerSpot() {
    const p = this.marker.position.clone();
    p.y -= 0.9;
    p.z += 0.7;
    return this.row.localToWorld(p);
  }

  /** A point in the scene in front of the output panel. */
  #outputSpot() {
    const r = this.canvas.getBoundingClientRect(), p = this.outputAt();
    const at = v3(clamp((p.x - r.left) / r.width * 2 - 1, -1.15, 1.15), clamp(1 - (p.y - r.top) / r.height * 2, -1.15, 1.15), 0.5);
    at.unproject(this.camera).sub(this.camera.position).normalize();
    return at.multiplyScalar(this.camera.position.distanceTo(this.towerAt) * 0.85).add(this.camera.position);
  }

  // -------------------------------------------------------------- camera

  resize() {
    const { clientWidth: w, clientHeight: h } = this.canvas;
    if (!w || !h) return;
    this.renderer.setSize(w, h, false);
    this.camera.aspect = w / h;
    this.camera.updateProjectionMatrix();
    this.dirty = true;
  }

  /** Looks at everything. */
  overview() {
    if (!this.size) return;
    const box = new THREE.Box3(
      v3(Math.min(-this.size.x - 0.5, this.row.position.x - 3.5 * CELL), 0.4, -this.size.z - 5),
      v3(Math.max(this.size.x + 0.5, this.towerAt.x + 2.6), 5.6, this.size.z + 0.6));
    const back = v3(-0.1, 0.46, 1).normalize(), { camera } = this;
    const right = v3(0, 1, 0).cross(back).normalize(), up = back.clone().cross(right);
    const tanY = Math.tan(camera.fov * Math.PI / 360), tanX = tanY * camera.aspect;
    const corners = Array.from({ length: 8 }, (_, i) => v3(i & 1 ? box.max.x : box.min.x, i & 2 ? box.max.y : box.min.y, i & 4 ? box.max.z : box.min.z));
    // The nearest place from which all corners are in view. Each round puts
    // what is seen in the middle of the picture, and then moves closer.
    const target = box.getCenter(v3(0, 0, 0));
    let far = 60;
    for (let round = 0; round < 8; round++) {
      const seen = corners.map((c) => {
        const p = c.clone().sub(target), deep = far - p.dot(back);
        return [p.dot(right) / deep, p.dot(up) / deep];
      });
      const mid = (k) => (Math.max(...seen.map((p) => p[k])) + Math.min(...seen.map((p) => p[k]))) / 2;
      target.addScaledVector(right, mid(0) * far).addScaledVector(up, mid(1) * far);
      far = Math.max(8, ...corners.map((c) => {
        const p = c.clone().sub(target);
        return p.dot(back) + Math.max(Math.abs(p.dot(right)) / tanX, Math.abs(p.dot(up)) / tanY);
      }));
    }
    camera.position.copy(target).addScaledVector(back, far * 1.02);
    this.controls.target.copy(target);
    this.controls.update();
    this.dirty = true;
  }

  setFollow(on) {
    this.follow = on;
    if (on && this.program) {
      // Closer, from the same direction.
      const from = this.camera.position.clone().sub(this.controls.target).setLength(15);
      this.controls.target.copy(this.pointer.position);
      this.camera.position.copy(this.pointer.position).add(from);
      this.controls.update();
    } else if (!on) this.overview();
  }

  /** Called for every frame. */
  frame(now) {
    const passed = Math.min(now - (this.last ?? now), 1000);
    this.last = now;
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
        this.dirty = true;
      }
    }
    if (!this.dirty) return;
    this.dirty = false;
    this.arcText.quaternion.copy(this.camera.quaternion);
    this.renderer.render(this.scene, this.camera);
  }

  /** What is at this place on the page: {op}, {index} or {cell}. */
  pick(x, y) {
    const r = this.canvas.getBoundingClientRect();
    this.ray.setFromCamera(new THREE.Vector2((x - r.left) / r.width * 2 - 1, 1 - (y - r.top) / r.height * 2), this.camera);
    const [hit] = this.ray.intersectObjects([...this.tower.map((e) => e.box.body), this.row, ...(this.tiles ? [this.tiles] : [])], true);
    if (!hit) return null;
    if (hit.object === this.tiles) return { op: hit.instanceId };
    const { box, column } = hit.object.userData;
    if (box) return { index: this.tower.find((e) => e.box === box).index, value: box.value };
    if (column) return { cell: String(this.origin + BigInt(column.rel)), value: column.value };
    return null;
  }
}
