// The colors in the output of a program, which it sets with the codes of a terminal: ESC [ 31 m.

const BASIC = ["#1f1f1f", "#d13438", "#2e9e44", "#b58900", "#3b78d8", "#a347ba", "#1a9ba1", "#c8c8c8",
  "#767676", "#ef5350", "#4cbf63", "#d7a514", "#5c9dff", "#c678dd", "#35bfc6", "#ffffff"];

/** One of the 256 colors: 16 with a name, a cube of 6 by 6 by 6, and 24 grays. */
function color(n) {
  if (n < 16) return BASIC[n];
  if (n >= 232) return `rgb(${Array(3).fill(8 + (n - 232) * 10)})`;
  return `rgb(${[36, 6, 1].map((part) => Math.floor((n - 16) / part) % 6).map((level) => level && 55 + level * 40)})`;
}

/** What the look becomes with the numbers of one code. */
function change(look, codes) {
  for (let i = 0; i < codes.length; i++) {
    const n = codes[i];
    if (n === 0) look = {};
    else if (n === 1) look = { ...look, bold: true };
    else if (n === 2) look = { ...look, dim: true };
    else if (n === 4) look = { ...look, under: true };
    else if (n === 7) look = { ...look, turned: true };
    else if (n === 22) look = { ...look, bold: false, dim: false };
    else if (n === 24) look = { ...look, under: false };
    else if (n === 27) look = { ...look, turned: false };
    else if (n >= 30 && n <= 37) look = { ...look, front: color(n - 30) };
    else if (n >= 40 && n <= 47) look = { ...look, back: color(n - 40) };
    else if (n >= 90 && n <= 97) look = { ...look, front: color(n - 82) };
    else if (n >= 100 && n <= 107) look = { ...look, back: color(n - 92) };
    else if (n === 39) look = { ...look, front: undefined };
    else if (n === 49) look = { ...look, back: undefined };
    else if ((n === 38 || n === 48) && codes[i + 1] === 5 && i + 2 < codes.length) {
      look = { ...look, [n === 38 ? "front" : "back"]: color(codes[i + 2] & 255) };
      i += 2;
    } else if (n === 38 || n === 48) break; // some other way to name a color
  }
  return look;
}

const styleOf = ({ front, back, bold, dim, under, turned }) => ({
  color: turned ? back ?? "var(--card)" : front, backgroundColor: turned ? front ?? "var(--foreground)" : back,
  fontWeight: bold ? 700 : undefined, opacity: dim ? 0.6 : undefined, textDecoration: under ? "underline" : undefined,
});

/** The output in pieces of one look each: [text, style], where text without a look has no style. */
export function colored(output) {
  if (!output.includes("\x1b[")) return [[output]];
  const pieces = [];
  let look = {};
  output.split(/\x1b\[([\d;]*)m/).forEach((part, i) => {
    if (i % 2) look = change(look, part.split(";").map(Number));
    else if (part) pieces.push(Object.values(look).some(Boolean) ? [part, styleOf(look)] : [part]);
  });
  return pieces;
}
