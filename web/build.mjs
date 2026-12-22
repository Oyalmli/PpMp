// Puts the visualizer together as one page that needs no server:
//
//   bun web/build.mjs build/ppmp.wasm build/visualizer.html
import { readFileSync, readdirSync, writeFileSync } from "node:fs";

const [wasm, target] = process.argv.slice(2);
const here = new URL(".", import.meta.url).pathname;
const read = (name) => readFileSync(here + name, "utf8");

async function bundle(name) {
  const built = await Bun.build({ entrypoints: [here + name], minify: true, format: "iife", target: "browser" });
  if (!built.success) throw new AggregateError(built.logs, `${name} did not build`);
  return await built.outputs[0].text();
}

// Input that shows what an example does. The others read nothing.
const inputs = {
  copy: { input: "one\ntwo\nthree\n", ends: true },
  sum: { input: "1\n20\n300\ndone\n" },
  dice: { seed: "42" },
};
const examples = readdirSync(here + "../examples").filter((f) => f.endsWith(".ppmp")).sort().map((file) => {
  const name = file.slice(0, -5);
  return { name, source: read("../examples/" + file), input: "", ends: false, seed: "0", ...inputs[name] };
});

const data = { wasm: readFileSync(wasm).toString("base64"), worker: await bundle("worker.js"), examples };
const parts = {
  STYLE: read("style.css"),
  DATA: JSON.stringify(data).replaceAll("<", "\\u003c"),
  SCRIPT: (await bundle("main.js")).replaceAll("</script", "<\\/script"),
};
const licence = read("node_modules/three/LICENSE").trim();
const page = read("index.html")
  .replace(/\/\*(STYLE|DATA|SCRIPT)\*\//g, (_, name) => parts[name])
  .replace("<html", () => `<!--\nThis page contains three.js.\n\n${licence}\n-->\n<html`);
writeFileSync(target, page);
console.log(`${target}: ${(page.length / 1e6).toFixed(1)} MB`);
