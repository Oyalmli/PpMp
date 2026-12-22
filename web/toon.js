// The look of the 3D views: toys of coloured plastic with a dark line around
// them. Light falls in a few flat steps, and the line is the same shape drawn
// a little larger and inside out.
import * as THREE from "three";

const steps = new THREE.DataTexture(new Uint8Array([95, 95, 165, 255]), 4, 1, THREE.RedFormat);
steps.minFilter = steps.magFilter = THREE.NearestFilter;
steps.needsUpdate = true;

// A shape can be made longer without stretching its round corners: the half
// on each side of the middle moves outwards. `stretch` is how much longer it
// gets, for one mesh (a vector) or for each instance (an attribute).
const STRETCH = `
#ifdef STRETCH_EACH
attribute vec3 stretch;
#else
uniform vec3 stretch;
#endif
`;
const none = new THREE.Vector3();

function bend(material, stretch, more) {
  if (stretch === "each") material.defines = { ...material.defines, STRETCH_EACH: "" };
  material.onBeforeCompile = (shader) => {
    if (stretch !== "each") shader.uniforms.stretch = { value: stretch ?? none };
    shader.vertexShader = STRETCH + shader.vertexShader.replace("#include <begin_vertex>", "#include <begin_vertex>\n\ttransformed += sign(position) * 0.5 * stretch;");
    more?.(shader);
  };
  return material;
}

/** The plastic. */
export function toon(color, stretch) {
  const material = new THREE.MeshToonMaterial({ color, gradientMap: steps });
  material.customProgramCacheKey = () => "toon";
  return bend(material, stretch, (shader) => {
    // Light catches the edges that turn away.
    shader.fragmentShader = shader.fragmentShader.replace("#include <opaque_fragment>", `
	float rim = 1.0 - abs(dot(normalize(normal), normalize(vViewPosition)));
	outgoingLight += (0.25 + 0.75 * diffuseColor.rgb) * smoothstep(0.60, 0.66, rim) * 0.10;
	#include <opaque_fragment>`);
  });
}

/** The line. All lines share one colour, which the theme sets. */
export const lineColor = new THREE.Color(0x18181b);

export function line(stretch, thick = 0.035) {
  const material = new THREE.MeshBasicMaterial({ side: THREE.BackSide });
  material.color = lineColor;
  material.customProgramCacheKey = () => "line";
  return bend(material, stretch, (shader) => {
    shader.uniforms.thick = { value: thick };
    shader.vertexShader = "uniform float thick;\n" + shader.vertexShader.replace("#include <project_vertex>", `#include <project_vertex>
	vec3 outward = normal;
	#ifdef USE_INSTANCING
		outward = mat3(instanceMatrix) * outward;
	#endif
	mvPosition.xyz += normalize(normalMatrix * outward) * thick;
	gl_Position = projectionMatrix * mvPosition;`);
  });
}

/** What the light sees of a stretched shape. */
export function shade(stretch) {
  const material = new THREE.MeshDepthMaterial();
  material.customProgramCacheKey = () => "shade";
  return bend(material, stretch);
}

const quiet = () => {};

/** A mesh with its line. `mesh.line` is the line. */
export function toy(geometry, material, { stretch, thick } = {}) {
  const mesh = new THREE.Mesh(geometry, material);
  mesh.castShadow = mesh.receiveShadow = true;
  mesh.line = new THREE.Mesh(geometry, line(stretch, thick));
  mesh.line.raycast = quiet;
  if (stretch) mesh.customDepthMaterial = shade(stretch);
  mesh.add(mesh.line);
  return mesh;
}

/** Many of one shape, each `[width, height, depth]` longer than the shape. */
export function toys(geometry, material, count, { thick } = {}) {
  const n = Math.max(1, count);
  geometry = geometry.clone();
  const stretch = new THREE.InstancedBufferAttribute(new Float32Array(n * 3), 3);
  geometry.setAttribute("stretch", stretch);
  const mesh = new THREE.InstancedMesh(geometry, material, n);
  mesh.castShadow = mesh.receiveShadow = true;
  mesh.customDepthMaterial = shade("each");
  mesh.line = new THREE.InstancedMesh(geometry, line("each", thick), n);
  mesh.line.instanceMatrix = mesh.instanceMatrix;
  for (const m of [mesh, mesh.line]) {
    m.count = count;
    m.raycast = quiet;
    m.frustumCulled = false;
  }
  mesh.add(mesh.line);
  mesh.stretch = (i, x, y, z) => stretch.setXYZ(i, x, y, z);
  mesh.free = () => {
    mesh.removeFromParent();
    geometry.dispose();
    for (const m of [mesh.material, mesh.customDepthMaterial, mesh.line.material, mesh, mesh.line]) m.dispose();
  };
  return mesh;
}

/** Frees what `toy` made; the geometry may be shared. */
export function freeToy(mesh) {
  mesh.material.dispose();
  mesh.line.material.dispose();
  mesh.customDepthMaterial?.dispose();
}

/** A round shape from its outline [radius, height], from the bottom up. */
export const turned = (points, around = 40) => new THREE.LatheGeometry(points.map(([r, y]) => new THREE.Vector2(r, y)), around);

/** A disc with round edges. */
export function disc(radius, high, edge = 0.08) {
  const points = [[0, 0]];
  for (let i = 0; i <= 4; i++) points.push([radius - edge + edge * Math.sin(i * Math.PI / 8), edge - edge * Math.cos(i * Math.PI / 8)]);
  for (let i = 0; i <= 4; i++) points.push([radius - edge + edge * Math.cos(i * Math.PI / 8), high - edge + edge * Math.sin(i * Math.PI / 8)]);
  points.push([0, high]);
  return turned(points);
}

/** The pointer: a pin that stands on its tip, at the origin. */
export function pin(color) {
  const points = [[0, 0]], r = 0.3, y = 0.66;
  for (let i = 0; i <= 14; i++) {
    const a = -0.62 + (i / 14) * (Math.PI / 2 + 0.62);
    points.push([r * Math.cos(a), y + r * Math.sin(a)]);
  }
  points[points.length - 1][0] = 0;
  const group = new THREE.Group();
  const body = toy(turned(points, 28), toon(color));
  body.receiveShadow = false;
  const eye = new THREE.Mesh(new THREE.SphereGeometry(0.125, 20, 14), new THREE.MeshBasicMaterial({ color: 0xffffff }));
  eye.position.set(0, y + 0.03, 0.2);
  group.add(body, eye);
  group.traverse((o) => { o.raycast = quiet; });
  return group;
}
