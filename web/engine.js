// The PPMP interpreter in WebAssembly. src/wasm/api.c is the other side.

const STOP = Symbol("an operation gave up");

export const MORE = 0, END = 1, ERROR = 2, WAIT = 3, BREAK = 4, STOPPED = 5;

const PATIENCE = 3000; // ms one operation may take before it is given up

export class Engine {
  /** module: a WebAssembly.Module. */
  constructor(module) {
    this.deadline = Infinity;
    this.patience = PATIENCE;
    const wasm = new WebAssembly.Instance(module, {
      env: {
        guard: (interp, steps) => {
          this.deadline = performance.now() + this.patience;
          const stack = this.wasm.__stack_pointer.value;
          try {
            return this.wasm.run_unguarded(interp, steps);
          } catch (e) {
            if (e !== STOP) throw e;
            this.wasm.__stack_pointer.value = stack;
            return -1;
          } finally {
            this.deadline = Infinity;
          }
        },
        escape: () => { throw STOP; },
        late: () => performance.now() > this.deadline ? 1 : 0,
        clock: () => performance.now() / 1000,
        die: (at, n) => { throw new Error(this.#text(this.#bytes(at, n))); },
      },
    });
    this.wasm = wasm.exports;
    this.chunk = 1000;
  }

  #bytes(at, n) { return new Uint8Array(this.wasm.memory.buffer, at, n); }
  #text(bytes) { return new TextDecoder().decode(bytes); }
  #out() { return this.#bytes(this.wasm.out_at() >>> 0, this.wasm.out_size() >>> 0); }
  #json() { return JSON.parse(this.#text(this.#out())); }

  #give(text) {
    const bytes = typeof text === "string" ? new TextEncoder().encode(text) : text;
    const at = this.wasm.room(bytes.length + 1) >>> 0;
    this.#bytes(at, bytes.length).set(bytes);
    return bytes.length;
  }

  kinds() {
    this.wasm.kinds();
    return this.#json();
  }

  /** Returns {ops, blocks}, or {error, line, col}. */
  load(source, seed = 0n) {
    const n = this.#give(source);
    this.wasm.load(n, BigInt.asIntN(64, BigInt(seed)));
    const program = this.#json();
    if (program.ops)
      program.ops = program.ops.map(([kind, arg, line, col, start, len]) => ({ kind, arg, line, col, start, len }));
    return program;
  }

  input(text, eof = false) { this.wasm.feed(this.#give(text), eof); }
  setBreak(op, on) { this.wasm.set_break(op, on); }

  /** Runs at most `steps` steps. Resume lets it start from a breakpoint. */
  go(steps, resume = false) {
    const status = this.wasm.go(BigInt(steps), resume);
    if (status === STOPPED) this.patience *= 4;
    else this.patience = PATIENCE;
    return status;
  }

  /** Runs for about `ms` milliseconds. */
  goFor(ms, resume = false) {
    const end = performance.now() + ms;
    for (;;) {
      const start = performance.now();
      const status = this.go(this.chunk, resume);
      const now = performance.now();
      if (now - start < ms / 8) this.chunk = Math.min(this.chunk * 2, 1e8);
      else if (now - start > ms / 2) this.chunk = Math.max(this.chunk >> 1, 1);
      if (status !== MORE || now >= end) return status;
      resume = false;
    }
  }

  back(steps) { this.wasm.back(BigInt(steps)); }

  error() {
    this.wasm.error();
    return this.#json();
  }

  view(most = 16) {
    this.wasm.view(most);
    return this.#json();
  }

  /** The last 16 KB of the output, as bytes. */
  output() {
    this.wasm.output();
    return this.#out().slice();
  }

  /** The i-th value from the top, the cell i after MP, or the value of the
   *  i-th key of the map that view() gave. */
  full(where, i) {
    this.wasm.full(["stack", "cell", "map"].indexOf(where), BigInt(i));
    return this.#json();
  }
}
