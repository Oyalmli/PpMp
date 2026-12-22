// A 3D view inside an element of the page. All views are drawn on one canvas
// that lies over the page, each in the rectangle of its own element, so a
// thing can also fly from one to another.
import * as THREE from "three";

const clamp = (x, a, b) => Math.min(b, Math.max(a, x));
const RAD = Math.PI / 360;

export class View {
  /** `lens` is the angle across the longer side of the view, in degrees. A
   *  small one keeps things at the edges of a wide view from leaning. */
  constructor(element, lens) {
    this.element = element;
    this.lens = lens;
    this.rect = { x: 0, y: 0, w: 0, h: 0 };
    this.camera = new THREE.PerspectiveCamera(lens, 1, 1, 900);
    const scene = this.scene = new THREE.Scene();

    scene.add(this.sky = new THREE.HemisphereLight(0xffffff, 0xd4d4d8, 1.7));
    const sun = this.sun = new THREE.DirectionalLight(0xffffff, 1.9);
    sun.castShadow = true;
    sun.shadow.mapSize.set(2048, 2048);
    sun.shadow.bias = -0.0004;
    sun.shadow.normalBias = 0.03;
    scene.add(sun);
    for (const light of [this.sky, sun]) light.layers.enable(1);

    // Nothing but the shadows is seen of the ground: the card shines through.
    this.shadows = new THREE.ShadowMaterial({ opacity: 0.12 });
    const ground = this.ground = new THREE.Mesh(new THREE.PlaneGeometry(600, 600), this.shadows);
    ground.rotation.x = -Math.PI / 2;
    ground.receiveShadow = true;
    ground.raycast = () => {};
    scene.add(ground);
  }

  /** The part of the view that the light has to reach. */
  light(from, size) {
    this.sun.position.copy(from);
    Object.assign(this.sun.shadow.camera, { left: -size, right: size, top: size, bottom: -size, near: 1, far: 120 });
    this.sun.shadow.camera.updateProjectionMatrix();
  }

  get seen() { return this.rect.w > 8 && this.rect.h > 8; }

  /** Reads where the element is on the canvas. Says what changed. */
  measure(origin) {
    const r = this.element.getBoundingClientRect(), old = this.rect;
    const rect = { x: r.left - origin.left, y: r.top - origin.top, w: r.width, h: r.height };
    const moved = rect.x !== old.x || rect.y !== old.y, sized = rect.w !== old.w || rect.h !== old.h;
    this.rect = rect;
    if (sized && this.seen) {
      const aspect = this.camera.aspect = rect.w / rect.h;
      this.camera.fov = Math.atan(Math.tan(this.lens * RAD) / Math.max(1, aspect)) / RAD;
      this.camera.updateProjectionMatrix();
    }
    return { moved, sized };
  }

  /** Where a point of the scene is on the canvas, and how large it looks there. */
  toCanvas(at) {
    this.camera.updateMatrixWorld();
    const deep = -at.clone().applyMatrix4(this.camera.matrixWorldInverse).z, p = at.clone().project(this.camera);
    return { x: this.rect.x + (p.x + 1) / 2 * this.rect.w, y: this.rect.y + (1 - p.y) / 2 * this.rect.h, unit: this.unitAt(deep) };
  }

  /** The pixels that a length of 1 takes at this distance. */
  unitAt(deep) { return this.rect.h / (2 * Math.tan(this.camera.fov * RAD) * deep); }

  /** The point of the scene that is seen at a place on the canvas, where a
   *  length of 1 takes `unit` pixels. */
  fromCanvas({ x, y, unit }) {
    this.camera.updateMatrixWorld();
    const { rect, camera } = this, tan = Math.tan(camera.fov * RAD), deep = this.unitAt(1) / unit;
    return new THREE.Vector3(((x - rect.x) / rect.w * 2 - 1) * tan * camera.aspect * deep, (1 - (y - rect.y) / rect.h * 2) * tan * deep, -deep).applyMatrix4(camera.matrixWorld);
  }

  draw(renderer, height) {
    if (!this.seen) return;
    const { x, y, w, h } = this.rect;
    renderer.setViewport(x, height - y - h, w, h);
    renderer.setScissor(x, height - y - h, w, h);
    renderer.render(this.scene, this.camera);
  }

  /** Draws what is on its way to another view, over the whole canvas. */
  drawFlying(renderer, width, height) {
    if (!this.seen) return;
    const { camera } = this, { x, y, w, h } = this.rect;
    renderer.setViewport(0, 0, width, height);
    renderer.setScissor(0, 0, width, height);
    renderer.clearDepth();
    camera.setViewOffset(w, h, -x, -y, width, height);
    camera.layers.set(1);
    renderer.shadowMap.autoUpdate = false;
    renderer.render(this.scene, camera);
    renderer.shadowMap.autoUpdate = true;
    camera.layers.set(0);
    camera.clearViewOffset();
  }

  /** Aims a ray at a place on the page. */
  aim(ray, x, y) {
    const r = this.element.getBoundingClientRect();
    ray.setFromCamera(new THREE.Vector2((x - r.left) / r.width * 2 - 1, 1 - (y - r.top) / r.height * 2), this.camera);
  }

  has(x, y) {
    const r = this.element.getBoundingClientRect();
    return this.seen && x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
  }

  /** The nearest place in the direction `back` from which a box is in view. */
  fit(box, back, margin = 1.06) {
    const { camera } = this, v3 = (x, y, z) => new THREE.Vector3(x, y, z);
    const right = v3(0, 1, 0).cross(back).normalize(), up = back.clone().cross(right);
    const tanY = Math.tan(camera.fov * RAD), tanX = tanY * camera.aspect;
    const corners = Array.from({ length: 8 }, (_, i) => v3(i & 1 ? box.max.x : box.min.x, i & 2 ? box.max.y : box.min.y, i & 4 ? box.max.z : box.min.z));
    // Each round puts what is seen in the middle of the picture, and then
    // moves closer.
    const target = box.getCenter(v3(0, 0, 0));
    let far = 100;
    for (let round = 0; round < 8; round++) {
      const seen = corners.map((c) => {
        const p = c.clone().sub(target), deep = far - p.dot(back);
        return [p.dot(right) / deep, p.dot(up) / deep];
      });
      const mid = (k) => (Math.max(...seen.map((p) => p[k])) + Math.min(...seen.map((p) => p[k]))) / 2;
      target.addScaledVector(right, mid(0) * far).addScaledVector(up, mid(1) * far);
      far = Math.max(6, ...corners.map((c) => {
        const p = c.clone().sub(target);
        return p.dot(back) + Math.max(Math.abs(p.dot(right)) / tanX, Math.abs(p.dot(up)) / tanY);
      }));
    }
    far = clamp(far * margin, 6, 400);
    return { target, position: target.clone().addScaledVector(back, far), far };
  }
}
