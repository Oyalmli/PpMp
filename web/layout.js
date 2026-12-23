// Where the panels are: columns of panels, from left to right. A layout is
// plain data, and every change gives a new one.
//
//   { columns: [{ w, panels: [id] }], h: { id: weight }, closed: [id], hidden: [id], full: id }

export const HEAD = 48;       // the height of a closed panel
export const GAP = 12;
const LEAST = { w: 220, h: 130 };

export const FIRST = {
  columns: [
    { w: 2.7, panels: ["program", "tape"] },
    { w: 1, panels: ["output", "map", "code", "input", "memory"] },
  ],
  h: { program: 2.3, tape: 1, output: 1.2, map: 1.2, code: 1.4, input: 1, memory: 1.2 },
  closed: ["code", "input", "memory"],
  hidden: [],
  full: null,
};
export const PANELS = Object.keys(FIRST.h);

/** A layout from storage, or undefined if it is not one. */
export function check(x) {
  try {
    // One from before there was a map gets that panel at the end.
    if (!x.h.map) {
      const last = x.columns.at(-1);
      x = { ...x, h: { ...x.h, map: FIRST.h.map }, columns: [...x.columns.slice(0, -1), { ...last, panels: [...last.panels, "map"] }] };
    }
    const all = x.columns.flatMap((c) => c.panels);
    const known = (list) => Array.isArray(list) && list.every((id) => PANELS.includes(id));
    const good = all.length === PANELS.length && PANELS.every((id) => all.includes(id) && x.h[id] > 0) &&
      x.columns.every((c) => c.w > 0 && c.panels.length) && known(x.closed) && known(x.hidden) && (x.full === null || known([x.full]));
    return good ? x : undefined;
  } catch { return undefined; }
}

const without = (list, id) => list.filter((x) => x !== id);
const mean = (list) => list.reduce((a, b) => a + b, 0) / list.length;

/** The columns with the panels that are shown. `at` is the column's number. */
const shown = (layout) => layout.columns
  .map((c, at) => ({ ...c, at, panels: c.panels.filter((id) => !layout.hidden.includes(id)) }))
  .filter((c) => c.panels.length);

/** The rectangles of the panels, and the bars between them that resize them. */
export function arrange(layout, width, height) {
  const rects = {}, bars = [];
  if (layout.full) return { rects: { [layout.full]: { x: 0, y: 0, w: width, h: height } }, bars, columns: [] };
  const columns = shown(layout), room = width - GAP * (columns.length - 1), sum = columns.reduce((s, c) => s + c.w, 0);
  let x = 0;
  columns.forEach((c, i) => {
    const w = room * c.w / sum, open = c.panels.filter((id) => !layout.closed.includes(id));
    const space = height - GAP * (c.panels.length - 1) - HEAD * (c.panels.length - open.length);
    const weights = open.reduce((s, id) => s + layout.h[id], 0);
    let y = 0;
    c.x = x;
    c.width = w;
    c.panels.forEach((id, k) => {
      const h = open.includes(id) ? Math.max(HEAD, space * layout.h[id] / weights) : HEAD;
      rects[id] = { x, y, w, h };
      y += h;
      const above = c.panels.slice(0, k + 1).findLast((p) => open.includes(p)), below = c.panels.slice(k + 1).find((p) => open.includes(p));
      if (above && below) bars.push({ key: `${above}/${below}/${k}`, above, below, x, y, w, h: GAP });
      y += GAP;
    });
    x += w + GAP;
    if (i < columns.length - 1) bars.push({ key: `column ${i}`, left: c.at, right: columns[i + 1].at, x: x - GAP, y: 0, w: GAP, h: height });
  });
  return { rects, bars, columns };
}

/** All panels below each other, for a narrow window. */
const NARROW = { program: 330, tape: 210, output: 230, map: 230, code: 260, input: 230, memory: 260 };
export function stack(layout, width) {
  const rects = {};
  let y = 0;
  for (const id of PANELS) {
    if (layout.hidden.includes(id)) continue;
    const h = layout.closed.includes(id) ? HEAD : NARROW[id];
    rects[id] = { x: 0, y, w: width, h };
    y += h + GAP;
  }
  return { rects, bars: [], columns: [], height: y - GAP };
}

/** Moves a bar by some pixels. */
export function resize(layout, bar, by, { rects }) {
  const share = (a, b, total, least) => {
    const both = a + b, low = Math.min(least, both / 2), first = Math.min(both - low, Math.max(low, a + by));
    return [total * first / both, total * (both - first) / both];
  };
  if (bar.above) {
    const [a, b] = share(rects[bar.above].h, rects[bar.below].h, layout.h[bar.above] + layout.h[bar.below], LEAST.h);
    return { ...layout, h: { ...layout.h, [bar.above]: a, [bar.below]: b } };
  }
  const wide = (at) => rects[layout.columns[at].panels.find((id) => rects[id])].w;
  const [a, b] = share(wide(bar.left), wide(bar.right), layout.columns[bar.left].w + layout.columns[bar.right].w, LEAST.w);
  return { ...layout, columns: layout.columns.map((c, i) => i === bar.left ? { ...c, w: a } : i === bar.right ? { ...c, w: b } : c) };
}

/** Takes a panel out and puts it at a place: {column, before} puts it in a
 *  column, before a panel or last, and {between} makes it a column of its own. */
export function put(layout, id, place) {
  const columns = layout.columns.map((c) => ({ ...c, panels: without(c.panels, id) }));
  if (place.between !== undefined) {
    columns.splice(place.between, 0, { w: mean(layout.columns.map((c) => c.w)) * 0.8, panels: [id] });
  } else {
    const { panels } = columns[place.column], at = place.before ? panels.indexOf(place.before) : panels.length;
    panels.splice(at, 0, id);
  }
  return { ...layout, columns: columns.filter((c) => c.panels.length) };
}

/** Where a panel lands if it is let go at this point: what `put` takes. */
export function placeAt(layout, id, width, height, x, y) {
  const rest = { ...layout, hidden: [...layout.hidden, id] }, { rects, columns } = arrange(rest, width, height);
  if (!columns.length) return undefined;
  const first = columns[0], last = columns.at(-1), edge = 56;
  if (columns.length < 4) {
    if (x < edge) return { between: first.at };
    if (x > width - edge) return { between: last.at + 1 };
    const gap = columns.slice(1).find((c) => Math.abs(x - (c.x - GAP / 2)) < edge);
    if (gap) return { between: gap.at };
  }
  const c = columns.findLast((k) => x >= k.x - GAP) ?? first;
  return { column: c.at, before: c.panels.find((p) => y < rects[p].y + rects[p].h / 2) };
}

/** Moves a panel one place with the menu or the keyboard. Undefined if it is
 *  already as far as it goes. */
export function nudge(layout, id, way) {
  const columns = shown(layout), i = columns.findIndex((c) => c.panels.includes(id)), c = columns[i];
  if (!c) return undefined;
  const k = c.panels.indexOf(id);
  if (way === "up") return k > 0 ? put(layout, id, { column: c.at, before: c.panels[k - 1] }) : undefined;
  if (way === "down") return k < c.panels.length - 1 ? put(layout, id, { column: c.at, before: c.panels[k + 2] }) : undefined;
  const next = columns[i + (way === "left" ? -1 : 1)];
  if (next) return put(layout, id, { column: next.at, before: next.panels[k] });
  // Beyond the last column it gets one of its own, if it had company.
  return c.panels.length > 1 && columns.length < 4 ? put(layout, id, { between: way === "left" ? c.at : c.at + 1 }) : undefined;
}

export const toggle = (layout, id) => ({ ...layout, closed: layout.closed.includes(id) ? without(layout.closed, id) : [...layout.closed, id] });
export const open = (layout, id) => ({ ...layout, closed: without(layout.closed, id), hidden: without(layout.hidden, id), full: layout.full === id ? id : null });
export const hide = (layout, id) => ({ ...layout, hidden: [...without(layout.hidden, id), id], full: layout.full === id ? null : layout.full });
export const enlarge = (layout, id) => ({ ...layout, closed: without(layout.closed, id), full: layout.full === id ? null : id });
