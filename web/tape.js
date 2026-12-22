// The memory as a paper tape on rollers. Each cell that is not 0 carries a
// block with its value, and a pin stands on the cell that MP points at.
import * as THREE from "three";
import { RoundedBoxGeometry } from "three/examples/jsm/geometries/RoundedBoxGeometry.js";
import { Text3, textMaterial } from "./text3d.js";
import { toy, toon, freeToy, disc, pin } from "./toon.js";
import { digits, isNegative, label, looksLikeText } from "./values.js";
import { View } from "./view.js";

export const CELL = 1.75; // from one cell to the next
const MOST = 24;          // cells shown on each side of the middle
const KNOWN = 40;         // cells the interpreter sends on each side of MP
const BACK = new THREE.Vector3(0, 0.34, 1).normalize();
const ROLLER = 0.52, ROLLERS = 3.5 * CELL;

export const VALUE = { number: 0xffffff, text: 0xb8e6fe, negative: 0xffb3b3, yes: 0xb9f8cf, no: 0xffb3b3, ink: 0x18181b };
export const TAPE = 0x14b8a6;

const clamp = (x, a, b) => Math.min(b, Math.max(a, x));
const v3 = (x, y, z) => new THREE.Vector3(x, y, z);

/** The colour of a value: what kind of value it is, as it is written. */
export function valueColor(value, mode) {
  if (isNegative(value)) return VALUE.negative;
  return mode === "text" || (mode === "auto" && looksLikeText(value)) ? VALUE.text : VALUE.number;
}

export const heightOf = (v) => v === "0" ? 0 : Math.min(0.62 + 0.2 * Math.log2(digits(v)), 2.2);

const plateShape = new RoundedBoxGeometry(1.52, 0.14, 1.2, 3, 0.07);
const blockShape = new RoundedBoxGeometry(1.36, 0.5, 0.86, 4, 0.12);

/** A cell: a plate on the tape, and a block that grows with the value. */
class Column extends THREE.Group {
  constructor(inks) {
    super();
    this.plate = toy(plateShape, toon(0xffffff), { thick: 0.028 });
    this.plate.userData.column = this;
    this.longer = v3(0, 0, 0);
    this.body = toy(blockShape, toon(0xffffff, this.longer), { stretch: this.longer });
    this.body.userData.column = this;
    this.name3 = new Text3(inks.name);
    this.name3.position.set(0, -0.27, 1.115);
    this.front = new Text3(inks.value);
    this.add(this.plate, this.body, this.name3, this.front);
  }

  write(value, mode) {
    if (value === this.value && mode === this.mode) return;
    this.value = value;
    this.mode = mode;
    if (value !== "0") {
      this.front.set(label(value, mode, 7), 0.46, 1.14);
      this.body.material.color.set(valueColor(value, mode));
    }
    this.stand(heightOf(value));
  }

  stand(h) {
    this.high = h;
    this.body.visible = this.front.visible = h > 0.02;
    this.longer.y = Math.max(0, h - 0.5);
    const flat = clamp(h / 0.5, 0.01, 1);
    this.body.scale.y = flat;
    this.body.position.y = 0.09 + h / 2;
    this.front.position.set(0, 0.09 + h / 2, 0.445);
    this.front.scale.y = flat;
  }

  free() {
    this.removeFromParent();
    freeToy(this.plate);
    freeToy(this.body);
    this.front.geometry.dispose();
    this.name3.geometry.dispose();
  }
}

export class Tape extends View {
  constructor(element) {
    super(element, 26);
    this.mode = "auto";
    this.ground.visible = false;   // the rollers turn in the air
    this.inks = { name: textMaterial(0xd4d4d8), value: textMaterial(VALUE.ink) };

    const row = this.row = new THREE.Group();
    this.scene.add(row);
    const longer = v3(0, 0, 0);
    this.belt = toy(new RoundedBoxGeometry(2, 0.5, 2.2, 3, 0.1), toon(0x3f3f46, longer), { stretch: longer });
    this.belt.position.y = -0.27;
    this.belt.longer = longer;
    row.add(this.belt);

    // The holes along the back edge and the rollers show that it moves.
    this.holes = new THREE.InstancedMesh(new THREE.CylinderGeometry(0.095, 0.095, 0.02, 14), new THREE.MeshBasicMaterial({ color: 0xa1a1aa }), 4 * (MOST + 3));
    this.holes.frustumCulled = false;
    row.add(this.holes);
    this.rollers = [];

    for (let i = -4; i <= 4; i++) {
      const roller = new THREE.Group();
      const body = toy(disc(ROLLER, 1.7), toon(0xe4e4e7));
      body.rotation.x = Math.PI / 2;
      body.position.z = -0.85;
      roller.add(body);
      for (let k = 0; k < 3; k++) {
        const dot = new THREE.Mesh(new THREE.CircleGeometry(0.09, 16), new THREE.MeshBasicMaterial({ color: 0x71717a }));
        dot.position.set(0.27 * Math.cos(k * 2.0944), 0.27 * Math.sin(k * 2.0944), 0.856);
        roller.add(dot);
      }
      roller.position.set(i * ROLLERS, -0.56 - ROLLER, 0);
      row.add(roller);
      this.rollers.push(roller);
    }

    for (const o of [this.belt, this.holes, ...this.rollers]) o.traverse((x) => { x.raycast = () => {}; });

    this.pin = pin(TAPE);
    row.add(this.pin);

    this.columns = new Map(); // by position after `origin`
    this.spare = [];
    this.origin = 0n;
    this.cells = new Map();
    this.middle = 0;          // the position in the middle of the view
    this.half = 6;            // cells seen on each side of it
    this.at = 0;              // where MP is, after `origin`
  }

  /** Looks at the tape from where it fills the height of the view. */
  refit() {
    if (!this.seen) return;
    const box = new THREE.Box3(v3(-1.9 * CELL, -1.62, -1), v3(1.9 * CELL, 2.75, 1.1));
    const { target, position, far } = this.fit(box, BACK, 1.02);
    this.camera.position.copy(position);
    this.camera.lookAt(target);
    this.camera.updateMatrixWorld();
    this.half = clamp(Math.tan(this.camera.fov * Math.PI / 360) * this.camera.aspect * far / CELL + 0.6, 1.5, MOST);
    this.light(v3(-9, 30, 9), Math.min(this.half * CELL + 3, 46));
    this.belt.longer.x = 2 * (this.half + 1) * CELL;
    this.middle = this.#middleFor(this.at);
    this.place();
  }

  rel(pos) { return Number(BigInt(pos) - this.origin); }
  x(rel) { return (rel - this.middle) * CELL; }
  heightAt(rel) { return this.columns.get(rel)?.high ?? 0; }

  /** The middle of the view that keeps position `rel` well in sight. */
  #middleFor(rel) {
    const slack = Math.max(0, this.half * 0.62 - 1);
    return clamp(this.middle, rel - slack, rel + slack);
  }
  middleFor(rel) { return this.#middleFor(rel); }

  /** Moves the view along the tape, as far as the cells are known. */
  pan(pixels) {
    const far = Math.max(0, KNOWN - this.half), cell = CELL * this.toCanvas(v3(0, 0, 0.5)).unit;
    this.middle = clamp(this.middle - pixels / cell, this.at - far, this.at + far);
    this.place();
    this.mark(this.at);
  }

  /** Makes sure that the columns that can be seen exist, and only those. */
  place() {
    const from = Math.ceil(this.middle - this.half - 0.5), to = Math.floor(this.middle + this.half + 0.5);
    for (const [rel, col] of this.columns) {
      if (rel >= from && rel <= to) continue;
      this.columns.delete(rel);
      this.spare.push(col);
      col.visible = false;
    }
    for (let rel = from; rel <= to; rel++) {
      let col = this.columns.get(rel);
      if (!col) {
        col = this.spare.pop() ?? new Column(this.inks);
        col.visible = true;
        col.rel = rel;
        col.named = undefined;
        this.columns.set(rel, col);
        this.row.add(col);
        col.write(this.cells.get(rel) ?? "0", this.mode);
        col.stand(heightOf(col.value));
        col.plate.material.color.set(rel === this.lit ? 0x99f6e4 : 0xfafafa);
      }
      const name = String(this.origin + BigInt(rel));
      if (col.named !== name) col.name3.set(col.named = name, 0.34, 1.6);
      col.position.x = this.x(rel);
    }
    const m = new THREE.Matrix4(), first = Math.floor(this.middle - this.half) - 1;
    const n = Math.min(this.holes.instanceMatrix.count, Math.ceil(2 * this.half + 4) * 2);
    for (let i = 0; i < n; i++) this.holes.setMatrixAt(i, m.makeTranslation(this.x(first + i / 2 + 0.25), -0.015, -0.86));
    this.holes.count = n;
    this.holes.instanceMatrix.needsUpdate = true;
    const far = ((this.origin % 1000n === 0n ? 0 : Number(this.origin % 1000n)) + this.middle) * CELL;
    const turn = far / ROLLER;
    this.rollers.forEach((r, i) => {
      r.rotation.z = turn + i;
      r.visible = Math.abs(r.position.x) < (this.half + 1) * CELL;
    });
  }

  /** Puts the pin on a cell, or between two while it moves. */
  mark(at) {
    this.at = at;
    const a = Math.floor(at), high = this.heightAt(a) + (this.heightAt(a + 1) - this.heightAt(a)) * (at - a);
    this.pin.position.set(this.x(at), 0.2 + high, 0);
    const here = Math.round(at);
    if (here === this.lit) return;
    this.columns.get(this.lit)?.plate.material.color.set(0xfafafa);
    this.columns.get(here)?.plate.material.color.set(0x99f6e4);
    this.lit = here;
  }

  show(state) {
    let rel = this.rel(state.mp);
    if (Math.abs(rel - this.middle) > 60 || Math.abs(rel) > 1e6) {
      this.origin = BigInt(state.mp);
      this.middle = rel = 0;
      for (const col of this.columns.values()) col.visible = false;
      this.spare.push(...this.columns.values());
      this.columns.clear();
    }
    this.cells = new Map(state.cells.map(([i, v]) => [rel + i, v]));
    this.middle = this.#middleFor(rel);
    this.place();
    for (const [at, col] of this.columns) {
      col.write(this.cells.get(at) ?? "0", this.mode);
      col.stand(heightOf(col.value));
    }
    this.mark(rel);
  }

  forget() {
    this.origin = 0n;
    this.middle = this.at = 0;
    this.cells.clear();
    this.columns.forEach((col) => col.write("0", this.mode));
  }

  setMode(mode) {
    this.mode = mode;
    for (const col of this.columns.values()) col.write(col.value, mode);
  }

  /** The middle of the block in a cell. */
  spot(rel) { return v3(this.x(rel), 0.35 + this.heightAt(rel) / 2, 0.3); }
  pinSpot() { return this.pin.position.clone().add(v3(0, 0.6, 0.3)); }
}
