const fs = require("node:fs");

let seed = 42;
function next() {
  seed = (Math.imul(seed, 1103515245) + 12345) & 0x7fffffff;
  return Math.floor(seed / 1000);
}
const sum = (a) => a.reduce((x, y) => x + y, 0);

const programs = {
  words() {
    const counts = new Map();
    for (const word of fs.readFileSync(0, "utf8").split(/\s+/)) {
      if (word) counts.set(word, (counts.get(word) ?? 0) + 1);
    }
    console.log(counts.size);
    console.log(Math.max(...counts.values()));
  },

  sort() {
    const a = Array.from({ length: 3_000_000 }, next);
    a.sort((x, y) => x - y);
    console.log(a.reduce((t, x, i) => t + x * (i % 7), 0));
  },

  queens() {
    const n = 12, cols = Array(n).fill(false), up = Array(2 * n).fill(false), down = Array(2 * n).fill(false);
    function place(r) {
      if (r === n) return 1;
      let count = 0;
      for (let c = 0; c < n; c++) {
        if (cols[c] || up[r + c] || down[r - c + n]) continue;
        cols[c] = up[r + c] = down[r - c + n] = true;
        count += place(r + 1);
        cols[c] = up[r + c] = down[r - c + n] = false;
      }
      return count;
    }
    console.log(place(0));
  },

  floyd() {
    const n = 400;
    const d = Array.from({ length: n }, (_, i) => Array.from({ length: n }, (_, j) => (((i * n + j) * 7919) % 1009) + 1));
    for (let k = 0; k < n; k++)
      for (let i = 0; i < n; i++) {
        const first = d[i][k];
        for (let j = 0; j < n; j++) d[i][j] = Math.min(d[i][j], first + d[k][j]);
      }
    console.log(sum(d.map(sum)));
  },

  life() {
    const n = 16384;
    let a = Array.from({ length: n }, () => (next() % 3 === 0 ? 1 : 0));
    for (let k = 0; k < 400; k++) {
      a = a.map((self, i) => {
        const up = i + n - 128, down = i + 128;
        const near = a[(up - 1) % n] + a[up % n] + a[(up + 1) % n] + a[(i + n - 1) % n]
          + a[(i + 1) % n] + a[(down - 1) % n] + a[down % n] + a[(down + 1) % n];
        return near === 3 || (near === 2 && self) ? 1 : 0;
      });
    }
    console.log(sum(a));
  },

  lcs() {
    const n = 3000;
    const x = Array.from({ length: n }, () => next() % 4);
    const y = Array.from({ length: n }, () => next() % 4);
    const d = Array.from({ length: n + 1 }, () => Array(n + 1).fill(0));
    for (let i = 1; i <= n; i++)
      for (let j = 1; j <= n; j++)
        d[i][j] = x[i - 1] === y[j - 1] ? d[i - 1][j - 1] + 1 : Math.max(d[i - 1][j], d[i][j - 1]);
    console.log(d[n][n]);
  },

  collatz() {
    const LIMIT = 600_000, lengths = Array(LIMIT).fill(0);
    function chain(n) {
      if (n === 1) return 1;
      if (n < LIMIT && lengths[n]) return lengths[n];
      const len = 1 + chain(n % 2 === 0 ? n / 2 : 3 * n + 1);
      if (n < LIMIT) lengths[n] = len;
      return len;
    }
    let best = 0;
    for (let i = 1; i < LIMIT; i++) best = Math.max(best, chain(i));
    console.log(best);
  },

  sieve() {
    const n = 10_000_000;
    const composite = Array(n).fill(false);
    let total = 0;
    for (let i = 2; i < n; i++) {
      if (composite[i]) continue;
      total += i;
      for (let j = i * i; j < n; j += i) composite[j] = true;
    }
    console.log(total);
  },

  // Each new random number takes the place of one that waits, which comes out.
  pi() {
    let state = 42n;
    const step = () => (state = BigInt.asUintN(64, state * 6364136223846793005n + 1442695040888963407n));
    const waiting = Array.from({ length: 1024 }, step);
    function number() {
      const made = step(), place = Number((made >> 32n) % 1024n), old = waiting[place];
      waiting[place] = made;
      return old;
    }
    let inside = 0;
    for (let i = 0; i < 3_000_000; i++) {
      const x = number() >> 34n, y = number() >> 34n;
      if (x * x + y * y < 1n << 60n) inside++;
    }
    console.log(inside);
  },
  startup() { console.log(0); },
};
programs[process.argv[2]]();
