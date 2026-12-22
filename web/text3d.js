// Text in the scene. All glyphs live in one texture, and a text is a few
// quads that point into it, so a label can change every frame.
import * as THREE from "three";

const CELL_W = 48, CELL_H = 88, COLS = 21, ROWS = 23;
export const GLYPH = 0.56; // width of a character for a height of 1

const canvas = document.createElement("canvas");
canvas.width = 1024;
canvas.height = 2048;
const g = canvas.getContext("2d");
const FONT = "700 74px 'Geist Mono Variable', ui-monospace, Menlo, Consolas, monospace";

const texture = new THREE.CanvasTexture(canvas);
texture.colorSpace = THREE.SRGBColorSpace;
texture.anisotropy = 8;

const slots = new Map();

function slot(ch) {
  let i = slots.get(ch);
  if (i !== undefined) return i;
  if (slots.size === COLS * ROWS) return slots.get("?");
  i = slots.size;
  slots.set(ch, i);
  draw(ch, i);
  return i;
}

function draw(ch, i) {
  const x = (i % COLS + 0.5) * CELL_W, y = (Math.floor(i / COLS) + 0.5) * CELL_H;
  g.save();
  g.font = FONT;
  g.textAlign = "center";
  g.textBaseline = "alphabetic";
  g.fillStyle = "#fff";
  // A capital letter stands in the middle.
  g.translate(x, y + g.measureText("H").actualBoundingBoxAscent / 2);
  const w = g.measureText(ch).width;
  if (w > CELL_W - 4) g.scale((CELL_W - 4) / w, 1);
  g.fillText(ch, 0, 0);
  g.restore();
  texture.needsUpdate = true;
}
for (let c = 32; c < 127; c++) slot(String.fromCharCode(c));
slot("\u2026");

/** Waits for the font of the page, and draws the characters again with it. */
export async function fontReady() {
  await document.fonts.load(FONT, "0").catch(() => {});
  g.clearRect(0, 0, canvas.width, canvas.height);
  for (const [ch, i] of slots) draw(ch, i);
}

export function textMaterial(color) {
  return new THREE.MeshBasicMaterial({ map: texture, color, transparent: true, depthWrite: false, side: THREE.FrontSide });
}

/** For the writing on the keys. One key is held down, and its writing goes
 *  down with it and turns white. The attribute `key` says which key it is on. */
export function keyMaterial(color) {
  const material = textMaterial(color);
  const held = material.held = { value: new THREE.Vector2(-1, 0) }; // key, how far down
  material.onBeforeCompile = (shader) => {
    shader.uniforms.held = held;
    shader.vertexShader = "attribute float key;\nuniform vec2 held;\nvarying float isHeld;\n" + shader.vertexShader.replace("#include <begin_vertex>",
      "#include <begin_vertex>\n\tisHeld = abs(key - held.x) < 0.5 ? 1.0 : 0.0;\n\ttransformed.y -= isHeld * held.y;");
    shader.fragmentShader = "varying float isHeld;\n" + shader.fragmentShader.replace("#include <map_fragment>",
      "#include <map_fragment>\n\tdiffuseColor.rgb = mix(diffuseColor.rgb, vec3(1.0), isHeld);");
  };
  return material;
}

/** Writes a glyph's quad: x, y is its lower left corner, in the plane that
 *  `up` says: "y" for standing text and "z" for text lying on the floor. */
export function quad(pos, uv, at, ch, x, y, w, h, lift = 0, flat = false) {
  const i = slot(ch), c = i % COLS, r = Math.floor(i / COLS);
  const u0 = c * CELL_W / 1024, u1 = (c + 1) * CELL_W / 1024;
  const v1 = 1 - r * CELL_H / 2048, v0 = 1 - (r + 1) * CELL_H / 2048;
  const corners = [[x, y, u0, v0], [x + w, y, u1, v0], [x + w, y + h, u1, v1], [x, y, u0, v0], [x + w, y + h, u1, v1], [x, y + h, u0, v1]];
  corners.forEach(([px, py, u, v], k) => {
    const p = (at * 6 + k) * 3;
    pos[p] = px;
    pos[p + 1] = flat ? lift : py;
    pos[p + 2] = flat ? -py : lift;
    uv[(at * 6 + k) * 2] = u;
    uv[(at * 6 + k) * 2 + 1] = v;
  });
}

/** One line of text, centred on its origin. */
export class Text3 extends THREE.Mesh {
  constructor(material, most = 24) {
    const geometry = new THREE.BufferGeometry();
    geometry.setAttribute("position", new THREE.BufferAttribute(new Float32Array(most * 18), 3));
    geometry.setAttribute("uv", new THREE.BufferAttribute(new Float32Array(most * 12), 2));
    geometry.setDrawRange(0, 0);
    super(geometry, material);
    this.most = most;
    this.text = "";
    this.frustumCulled = false;
    this.renderOrder = 2;
    this.raycast = () => {};
  }

  /** Characters of height `size`, made smaller if they would be wider than `room`. */
  set(text, size, room = Infinity) {
    const chars = [...text].slice(0, this.most), key = `${text}|${size}|${room}`;
    if (key === this.text) return;
    this.text = key;
    const w = Math.min(size * GLYPH, room / Math.max(1, chars.length)), h = w / GLYPH;
    const { position, uv } = this.geometry.attributes;
    chars.forEach((ch, i) => quad(position.array, uv.array, i, ch, (i - chars.length / 2) * w, -h / 2, w, h));
    position.needsUpdate = uv.needsUpdate = true;
    this.geometry.setDrawRange(0, chars.length * 6);
  }
}
