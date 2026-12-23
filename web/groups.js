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
export const GROUP_OF = { math: "+-*/%_&|~=<>!u", stack: ":$zor", tape: "gsxmt^vjJ", map: "GSA", flow: "{}@?;[]()", text: ",likhbawWpPfcCnN" };

export function groupOf(kind) {
  for (const [name, chars] of Object.entries(GROUP_OF)) if (kind.ch && chars.includes(kind.ch)) return GROUPS[name];
  return GROUPS.value;
}
