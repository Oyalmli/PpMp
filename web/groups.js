/** What the operations do. The keys and the source have the same colours. */
export const GROUPS = {
  value: { name: "Values", color: "#ffffff" },
  math: { name: "Math", color: "#ffd230" },
  stack: { name: "Stack", color: "#bbf451" },
  tape: { name: "Tape", color: "#5eead4" },
  map: { name: "Map", color: "#ffa36b" },
  flow: { name: "Flow", color: "#c4b4ff" },
  text: { name: "Text, input and output", color: "#fda5d5" },
};
export const GROUP_OF = { math: "+-*/%_&|~=<>!u", stack: ":$zor", tape: "gsxmt^vjJRKD", map: "GSA", flow: "{}@?;[]()'T", text: ",likhbawWpPfcCnNI" };

/** What an operation does. A function, as in 'gcd, is one key for two of them. */
export function helpOf(op, kind) {
  if (op.text?.[0] === "'") return op.text.endsWith("{") ? "Make a function, and skip past its }" : "Call the function";
  return op.text === "}" && kind.ch === "$" ? "Drop the pointer, since a function leaves nothing here" : kind.help;
}

export function groupOf(kind) {
  for (const [name, chars] of Object.entries(GROUP_OF)) if (kind.ch && chars.includes(kind.ch)) return GROUPS[name];
  return GROUPS.value;
}
