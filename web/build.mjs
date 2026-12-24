// Puts the visualizer together as one page that needs no server:
//
//   bun web/build.mjs build/ppmp.wasm build/visualizer.html
import { existsSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import tailwind from "bun-plugin-tailwind";

const [wasm, target] = process.argv.slice(2);
const here = new URL(".", import.meta.url).pathname;
const read = (name) => readFileSync(here + name, "utf8");

/** Bundles a script and what it imports: its code, its style, and the names
 *  of the packages that are in it. */
async function bundle(name) {
  const built = await Bun.build({
    entrypoints: [here + name], minify: true, format: "iife", target: "browser", metafile: true, plugins: [tailwind],
    define: { "process.env.NODE_ENV": '"production"' }, loader: { ".woff2": "dataurl" },
  });
  if (!built.success) throw new AggregateError(built.logs, `${name} did not build`);
  const text = async (end) => (await Promise.all(built.outputs.filter((o) => o.path.endsWith(end)).map((o) => o.text()))).join("\n");
  const packages = Object.keys(built.metafile.inputs).flatMap((path) => /.*node_modules\/((?:@[^/]+\/)?[^/]+)\//.exec(path)?.[1] ?? []);
  return { script: await text(".js"), style: await text(".css"), packages: new Set(packages) };
}

// Input that shows what an example does. The others read nothing.
const inputs = {
  copy: { input: "one\ntwo\nthree\n", ends: true },
  sum: { input: "1\n20\n300\ndone\n" },
  dice: { seed: "42" },
  klokkekabal: { seed: "" /* other decks each time */ },
  klokkekabal_pappa: { seed: "" },
  words: { input: "apple\npear\napple\nplum\npear\napple\n", ends: true },
};
const examples = readdirSync(here + "../examples").filter((f) => f.endsWith(".ppmp") && f !== "ping.ppmp" /* needs a system */).sort().map((file) => {
  const name = file.slice(0, -5);
  let source = read("../examples/" + file);
  if (name === "klokkekabal_pappa") source = source.replace(/^.*'(clock|timing|speed)\b.*\n/gm, ""); // it asks the system for the time
  return { name, source, input: "", ends: false, seed: "0", ...inputs[name] };
});

const [worker, main] = [await bundle("worker.js"), await bundle("main.jsx")];
const data = { wasm: readFileSync(wasm).toString("base64"), worker: worker.script, examples };
const parts = {
  STYLE: main.style.replaceAll("</style", "<\\/style"),
  DATA: JSON.stringify(data).replaceAll("<", "\\u003c"),
  SCRIPT: main.script.replaceAll("</script", "<\\/script"),
};

// The licences of what the page contains; packages with the same text share it.
const licences = new Map();
for (const name of [...main.packages, "tailwindcss", "tw-animate-css", "@fontsource-variable/geist", "@fontsource-variable/geist-mono"].sort()) {
  const at = `node_modules/${name}/`, file = ["LICENSE", "LICENSE.md", "LICENSE.txt", "license"].find((f) => existsSync(here + at + f));
  const text = file ? read(at + file).trim() : `Licence: ${JSON.parse(read(at + "package.json")).license}`;
  licences.set(text, new Set([...licences.get(text) ?? [], name]));
}
const notice = [...licences].map(([text, names]) => `${[...names].join(", ")}\n\n${text}`).join("\n\n----\n\n").replaceAll("--", "- -");
const page = read("index.html")
  .replace(/\/\*(STYLE|DATA|SCRIPT)\*\//g, (_, name) => parts[name])
  .replace("<html", () => `<!--\nThis page contains parts of these packages, and its controls come from\nshadcn/ui (MIT, https://ui.shadcn.com).\n\n${notice}\n-->\n<html`);
writeFileSync(target, page);
console.log(`${target}: ${(page.length / 1e6).toFixed(1)} MB`);
