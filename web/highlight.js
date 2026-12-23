// The colours of the source, with TanStack Highlight. PPMP is a language of
// its own there: every operation gets the colour of its key in the 3D view.
import { createHighlighter, defineLanguage, renderNodesToHtml, renderTokens } from "@tanstack/highlight/core";
import { GROUP_OF } from "./groups.js";

const NAMES = { math: "operator", stack: "variable", tape: "property", map: "type", flow: "keyword", text: "function" };
const nameOf = new Map(Object.entries(GROUP_OF).flatMap(([group, chars]) => [...chars].map((ch) => [ch, NAMES[group]])));

/** Numbers in other bases have a letter in second place, and a shade of their own. */
const BASES = { x: "hex", o: "octal", b: "binary" };

const ppmp = defineLanguage({
  name: "ppmp",
  tokenize(code) {
    const ranges = [];
    // Comments and texts first, as anything can be in them. The last are functions, as
    // in 'gcd, and all other operations.
    for (const m of code.matchAll(/(#[^\n]*)|("(?:\\[^]|[^"\\])*"?)|(0x[0-9a-fA-F]+|0o[0-9]+|0b[0-9]+|[0-9]+)|('[A-Za-z_]\w*|\S)/g)) {
      const className = m[1] ? "comment" : m[2] ? "string" : m[3] ? BASES[m[3][1]] ?? "number" : nameOf.get(m[4][0]);
      if (className) ranges.push({ start: m.index, end: m.index + m[0].length, className });
    }
    return ranges;
  },
});
const highlighter = createHighlighter({ languages: [ppmp], fallbackLanguage: "ppmp" });

export const tokensOf = (source) => highlighter.tokenize(source, { lang: "ppmp" }).tokens;

/** The source as HTML, which the highlighter escapes. `marks` are
 *  [start, end, class name] and must not overlap. */
export const toHtml = (tokens, marks) => renderNodesToHtml(renderTokens(tokens, { decorations: marks.map(([a, b, className]) => ({ range: [a, b], className })) }));
