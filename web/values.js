// How values are written on boxes.

/** A value from the interpreter is "123", or {bits, neg, head} if long. */
export const isLong = (v) => typeof v !== "string";
export const isNegative = (v) => isLong(v) ? v.neg : v[0] === "-";

/** About how many decimal digits it has. */
export const digits = (v) => isLong(v) ? Math.round(v.bits * 0.30103) : v.length - (v[0] === "-" ? 1 : 0);

const NAMES = { 0: "\\0", 9: "\\t", 10: "\\n", 13: "\\r", 27: "\\e" };

export function fromHex(hex) {
  const bytes = new Uint8Array(hex.length / 2);
  for (let i = 0; i < bytes.length; i++) bytes[i] = parseInt(hex.substr(2 * i, 2), 16);
  return bytes;
}

/** The bytes of a value read as text, first byte first, at most `most`. */
export function bytesOf(v, most = 48) {
  if (isNegative(v)) return new Uint8Array();
  if (isLong(v)) return fromHex(v.head).slice(0, most);
  const bytes = [];
  for (let n = BigInt(v); n && bytes.length < most; n >>= 8n) bytes.push(Number(n & 255n));
  return Uint8Array.from(bytes);
}

/** Text with the characters that cannot be seen written out. */
export function visible(bytes) {
  let text = "";
  for (const ch of new TextDecoder().decode(bytes)) {
    const code = ch.codePointAt(0);
    text += NAMES[code] ?? (code < 32 || (code > 126 && code < 160) ? "\\" + code : ch);
  }
  return text;
}

/** Is this value more likely to be text than a number? */
export function looksLikeText(v) {
  if (isNegative(v) || (!isLong(v) && v.length < 5)) return false;
  let bytes = bytesOf(v);
  if (bytes.length < 3 || bytes.includes(0)) return false;
  if (isLong(v)) bytes = bytes.slice(0, 40); // may be cut inside a character
  const text = new TextDecoder().decode(bytes).replace(/\ufffd{1,3}$/, "");
  return ![...text].some((ch) => {
    const code = ch.codePointAt(0);
    return code === 0xfffd || (code < 32 && code !== 10 && code !== 9 && code !== 13) || (code > 126 && code < 160);
  });
}

function middle(s, most) {
  const chars = [...s];
  if (chars.length <= most) return s;
  const head = Math.ceil((most - 1) / 2);
  return chars.slice(0, head).join("") + "\u2026" + chars.slice(chars.length - (most - 1 - head)).join("");
}

/** The label of a value: mode is "number", "text" or "auto". */
export function label(v, mode = "number", most = 14) {
  if (mode === "text" ? !isNegative(v) : mode === "auto" && looksLikeText(v)) {
    const whole = isLong(v) ? "" : visible(bytesOf(v, 64));
    const chars = isLong(v) ? [...visible(bytesOf(v))] : [...whole];
    const room = most - 2;
    return `"${chars.length > room || isLong(v) ? chars.slice(0, room - 1).join("") + "\u2026" : whole}"`;
  }
  if (isLong(v)) return `${v.neg ? "-" : ""}~2^${v.bits - 1}`;
  return middle(v, most);
}
