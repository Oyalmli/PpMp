# PPMP 2

An implementation of the PPMP 2 language in C, following the
[language specification](SPECIFICATION.md).

```
make            # builds ./ppmp
make -j4 test   # runs every test: programs, sessions and the terminal view
make visualizer # builds build/visualizer.html
make -j2 test-visualizer
```

```
ppmp examples/fibonacci.ppmp             # opens the terminal view
ppmp run examples/factorial.ppmp
ppmp run examples/dice.ppmp --seed 42
ppmp build examples/fizzbuzz.ppmp        # makes examples/fizzbuzz
ppmp build examples/factorial.ppmp --explain-memory
```

## What is here

| Part | State |
| --- | --- |
| Every operation, BigInt values, text, the tape, the map | Done |
| Functions with names, as in `'gcd{ ... }` | Done |
| `I`, which calls the operating system | Done, though a web page has none |
| Threads: `T`, and `R`, `K` and `D` for the main tape | Done, one after another in the interpreter and on a web page |
| `ppmp run`, with `--seed`, `--max-memory` and `--threads` | Done |
| Execution trace (`ppmp run --trace FILE`) | Done |
| `ppmp build`, compiling to C with the same runtime | Done |
| `ppmp build --precompute N`, running the start of a program while building it | Done |
| Memory analysis: warnings from `ppmp build`, `--explain-memory`, `--no-memory-warnings` | Done |
| Terminal view (`ppmp`, `ppmp FILE`) | Done |
| WebAssembly build and the 3D visualizer (`make visualizer`) | Done |

## Layout

| Path | Holds |
| --- | --- |
| `src/rt/` | The runtime: values, the tape (`tape.c` near cell 0, `far.c` elsewhere), the map (`map.c`), input and output, one function per operation, and calls to the system (`system.c`). The interpreter links it, and so do compiled programs, so both behave the same. `ntt.c` multiplies very long numbers, `start.c` is how a compiled program starts, and `show.c` shows output in a terminal soon. |
| `src/parse.c` | Source text to a list of operations |
| `src/interp.c` | The interpreter that goes step by step, and the trace. It can run a limited number of steps and pauses when it needs input. The terminal view and the visualizer use it. |
| `src/fast.c` | The fast interpreter, which `ppmp run` uses when it writes no trace. It translates the program to instructions of its own first. |
| `src/handover.c`, `src/load.c` | Compile a program while `ppmp run` runs it, put the result into the same process, and let it take over |
| `src/emit.c` | PPMP to C. It follows the stack while writing and keeps values in C variables where it can. |
| `src/emit_text.h`, `src/emit_wide.h`, `src/emit_bare.h`, `src/emit_mp.h` | The parts of it for texts, for numbers of up to 127 bits, for numbers that are not doubled, and for the cells around MP |
| `src/precompute.c`, `src/emit_start.h` | `--precompute`: runs the start of a program, and writes what it left into the C |
| `src/ranges.c` | Which numbers and positions are possible in a program, so that tests can be left out |
| `src/sweep.c` | Loops along the tape that a compiled program can do many passes of at once |
| `src/compile.c` | `ppmp build`: runs the C compiler on the result, and links it with the runtime |
| `tools/embed.c` | Puts the runtime into `ppmp`, as C and in compiled form |
| `src/analyze.c` | The memory analysis |
| `src/session.c` | A program being explored: snapshots, stepping back, undo, typed lines. It knows nothing about a screen. |
| `src/tui.c` | The terminal view: panes, commands and keys |
| `src/screen.c` | The terminal itself: a grid of characters, and key sequences |
| `src/main.c` | The `ppmp` command |
| `src/wasm/` | What the WebAssembly build adds: the functions the page calls, and the small part of a C library that the core needs |
| `web/engine.js`, `web/worker.js` | The interpreter in the page, and the background worker it runs in |
| `web/player.js` | Runs programs and holds what the page shows |
| `web/scene.js`, `web/tape.js` | The two 3D views: the program with its stack, and the tape. The movements are in `scene.js` |
| `web/view.js`, `web/toon.js`, `web/text3d.js` | What the views share: one canvas, the look, and text in 3D |
| `web/app.jsx`, `web/panels.jsx`, `web/layout.js` | The page, and the panels that can be moved |
| `web/highlight.js`, `web/groups.js`, `web/colors.js` | The colours of the source, of the keys and of the output |
| `web/components/ui/` | Components from shadcn/ui, as its tool wrote them (`web/components.json` has the settings) |
| `web/build.mjs` | Puts all of it into one file |
| `tests/*.test` | Test cases, run by `tests/run.sh` |
| `tests/fuzz.py` | Checks arithmetic and text operations against Python's integers |
| `tests/run_fuzz.py` | Checks that the fast interpreter does what the step-by-step one does, on random programs. With `PPMP_BUILD=1` it checks compiled code instead |
| `tests/tape_fuzz.py` | Checks storing, reading and clearing cells against a Python dictionary |
| `tests/map_fuzz.py` | Does the same for the map, with numbers and texts of every length as keys |
| `tests/build_test.py` | Checks that `ppmp build` links the compiled runtime, and that it can do without |
| `tests/handover_test.py` | Checks that `ppmp run` does the same when compiled code takes over, on long programs and on random ones |
| `tests/show_test.py` | Checks in a pseudo terminal that output is seen soon, and only once |
| `tests/build_fuzz.py` | Checks that compiled random programs do what interpreted ones do |
| `tests/klokkekabal.py`, `tests/klokkekabal_pappa.py` | Check the examples of those names against a second version of each in Python |
| `tests/threads_fuzz.py` | Does the same for random programs with threads, with one and with many at the same time |
| `tests/calls_fuzz.py` | Does the same for functions with names and in cells, tables of blocks and stacks of unknown height |
| `tests/text_fuzz.py` | Does the same for texts and for numbers of 64 to 127 bits |
| `tests/modulo_fuzz.py` | Does the same for sums and differences with a `%` after them, which compiled programs often do without a division |
| `tests/frames_fuzz.py` | Does the same for functions that use the cells around MP, and for ifs around ifs |
| `tests/ifs_fuzz.py` | Does the same for ifs inside ifs that pick or compute small numbers |
| `tests/precompute_fuzz.py` | Does the same for `--precompute`, stopping after a different number of steps each time |
| `tests/own_fuzz.py` | Does the same for numbers of 62 to 200 bits in cells, which compiled programs keep in C variables or as plain numbers of 64 bits where they can |
| `tests/ranges_fuzz.py` | Checks the proofs that let compiled programs leave out tests, with values and positions close to the limits |
| `tests/cells_fuzz.py` | Does the same for the sizes of cells, with numbers right at the limits on the main tape and on those of threads |
| `tests/sweep_fuzz.py` | Does the same for loops along the tape, which compiled programs do many passes of at once |
| `tests/analysis_fuzz.py` | Checks what the memory analysis says about random programs against traces of them running |
| `tests/session_test.c` | Checks stepping back and undo on random programs, against the states seen on the way forward |
| `tests/tui.py` | Tests the terminal view in a pseudo terminal, with `tests/term.py` as its screen |
| `tests/big_test.c` | Checks products of very long numbers against the method for shorter ones |
| `tests/alloc_test.c` | Tests the allocator of the WebAssembly build |
| `tests/wasm_test.mjs` | Runs the test cases in the WebAssembly build |
| `tests/visualizer.mjs` | Tests the page in Chrome or Edge without a window |
| `bench/` | Programs that measure speed, and the scripts that time them |
| `examples/` | The example programs from the specification, `words.ppmp`, which uses the map, `klokkekabal.ppmp`, which plays a patience with playing cards, `klokkekabal_pappa.ppmp`, which plays it with other rules and counts the points of a hundred million decks in threads, and `ping.ppmp`, a small web server |

`ppmp build` uses `cc`, `clang` or `gcc`, whichever it finds first. `PPMP_CC`
names another compiler and `PPMP_CFLAGS` replaces `-O2 -falign-loops=32`.

`make` compiles the runtime once for each kind of cell, and once for threads, and puts the results into
`ppmp`. A program is linked with one of them, so the C compiler only has the
program itself to do, which takes less than half the time. The runtime is
compiled along with it for `--emit-c`, `PPMP_CC` and `PPMP_CFLAGS`, and whenever
linking does not work.

## Functions

```
'gcd{ :{ zo% 'gcd }{$}; }        # makes a function
1071 462 'gcd p                  # calls it, and writes 21
```

`'name{` makes a function and leaves nothing on the stack. `'name` calls it. It takes
its values from the stack and leaves its results there, like every block. A name has
letters, digits and `_`, and does not start with a digit. There is no space between
the name and its `{`: `'name {` is a call, and then a block.

A function can be called before the place where it is made, and even if the program never
gets there, so functions can call each other. All names are known everywhere, also those
made inside of a block. A name can be made only once. `{'gcd}` is a pointer to a block
that calls the function, for a cell or for another function.

Calls by name are for the compiler what `{ ... }@` is: it knows which block
runs. So they are at least as fast as calls through a cell, as in `1tg@`, which can change
at any time.

## Calling the operating system

`I` calls a function of the system's C library by its name:

```
"HOME" "getenv t:t"I w           # writes the home folder
1tg 4096 "read nb"I              # reads up to 4096 bytes from what cell 1 has open
```

The text before `I` has the name, and one letter for each value the function takes. It
has to stand right there, since it says how many values there are.

| Letter | The function gets | Takes from the stack |
| --- | --- | --- |
| `n` | A number | The number |
| `t` | The place of a text, with zeros after it | The text |
| `b` | The place of an empty text and its size, which are two values | The size. The text that is there afterwards goes to the stack, under the result |

The result is a number of 32 bits, as most functions have. `:n` after the letters is for
one of 64 bits, as in `"lseek nnn:n"`, and `:t` for a text, as in `"getenv t:t"`. If a
function gives -1 and the system says why, the result is the number of that error
below zero: `99 "close n"I` gives -9.

A function can take 8 values at most, and none that are not whole numbers. The names
are looked up when the program is loaded or compiled, so a wrong one is found before
anything runs. What the numbers mean depends on the system: `examples/ping.ppmp`
says what to change for Linux. PPMP cannot know what a function does with the
values, so a wrong letter or size can crash the program.

Each call is made once, also when a program starts over as compiled code. It notes what
the calls gave, and gets the same answers again. A program that `ppmp build` makes can only
do that if it is clear beforehand that this takes no more than 16 MB, as for calls outside of
loops or in those with a known end. Otherwise it never starts over, so it cannot count on
the blocks in its cells. That costs speed only in programs that call many blocks through cells.

The terminal view remembers the results. Going back and running on gives the same ones
without calling again. `.undo` and `.reset` close what the program had opened, but
nothing else can be taken back.

## Threads

`T` runs a block many times, at the same time:

```
1000{ :* 0D }T                   # thread n adds n * n to cell 0
0tgp                             # writes 332833500
```

`n{ ... }T` runs the block n times, as threads 0 to n - 1, and goes on when all of them are
done. As many run at once as the computer has cores. So a program can ask for a thousand
threads, and each one costs next to nothing.

A thread has a stack with only its number on it, and a tape and a map of its own that
begin empty. They are gone when it ends. It can neither read input nor start threads. Only
the main tape lasts, which is that of the program, and three operations use it:

| | Stack | What it does |
| --- | --- | --- |
| `R` | ( n -> a ) | Reads cell n of the main tape |
| `K` | ( a n -> ) | Keeps a in cell n of the main tape |
| `D` | ( a n -> ) | Adds a to cell n of the main tape, with nothing coming in between |

They do not use or move MP. Outside of threads they work as well, on the same tape as
`g` and `s`. Here each thread uses what the main program has left in cell 5:

```
7 5ts
'work{ 5R+ p10w }
3{'work}T                        # writes 7, 8 and 9
```

A program with threads does the same each time, however many run at once:

- What threads write comes in the order of their numbers. It waits in memory while those
  before them still run.
- Each thread has random numbers of its own, which follow from `--seed` and its number.
- If threads fail, the program ends with the error of the first one by number, after the
  output of those before it.

That is up to the program in one case: when a thread changes a cell of the main tape and
another one reads it with `R` or changes it with `K`. Then it depends on which is first. `D` is
safe, as sums do not depend on the order. Threads cannot wait for each other with `R`, since
they may also run one after another. The usual way is a cell for each thread, `K` at
the end, and a look at all of them in the main program, as `examples/klokkekabal_pappa.ppmp`
does.

`--threads N` limits how many run at once, for `ppmp run` and for compiled programs. The
interpreter, the terminal view and the web page run threads one after another, which
gives the same. `.step` goes through them like through any block, and the view says which
thread it is in. `ppmp run` hands long programs over to compiled code, and that uses all cores.

A program without threads is compiled as before and costs nothing extra. In one with
threads, a block takes about as long as without them. After a `T` the other cores stay awake
for 50 microseconds, so that the next one starts at once. If they sleep, it takes some 20
microseconds to wake them. A `T` that was done in less than 4 microseconds the last time runs
on one core, as waking others would take longer. So a program can use thousands of small `T`s.
How little a single thread does hardly matters either: ten million that each add their number
to a cell take 10 ms.
Cores that add to the same cell do not wait for each other, since each adds up its own share
first and puts it on the main tape after a number of threads.

## Output in a terminal

Output is collected and written 64 KB at a time, before the program waits for something
and at its end. In a terminal it is also seen 0.1 to 0.2 seconds after the program wrote
it: another thread writes what is there by then (`src/rt/show.c`). The program itself
does no more than before, so this costs no speed. Pipes and files get their output as
they always did, and so does a process that a program makes with `"fork"I`.

## From the interpreter to compiled code

`ppmp run` starts a program in the interpreter at once. If it still runs after 10
ms, another thread compiles it meanwhile, as `ppmp build` would. That takes 50 to
250 ms, depending on the program. Then the compiled code takes over: it starts from the
beginning with the same random numbers and the input that was read so far, and
leaves out the output that is already written. So a long program runs nearly as
fast as a compiled one, and a short one never waits for a compiler.

Calls to the operating system are not made twice. The interpreter notes what each of
them gave, and the compiled program gets those answers until it has caught up. If they
take more than 64 MB, the program stays in the interpreter. It also does if it uses
`fork`, `wait` or `exec` and the like, as the compiler is another process, which such a
program would come across.

The work until then is done twice. A program that spends its time in products of
large numbers, which both do equally fast, loses up to those 250 ms once.

It happens on macOS on ARM with Apple's command line tools, and not with `--trace` or
`--max-memory`. Everywhere else `ppmp run` stays in the interpreter. The code
does not become a file, since macOS checks a new program for more than 100 ms
before it starts, so `src/load.c` does the work of a linker in memory.

`PPMP_SWITCH=off` turns it off and `PPMP_SWITCH=tell` has it say when it happens.
For tests, `PPMP_SWITCH=1000` lets it happen after 1000 steps, however long the
compiler takes.

## Compiled programs

`ppmp build` works out where every value on the stack is and keeps it in a C
variable, which the C compiler puts in a register. In `[::*7%g+s1-:]` nothing
is left of the stack. A block that always takes and leaves the same number of
values becomes a C function with parameters and a result.

Values go to the stack in memory where their number cannot be known before the
program runs: around a loop that leaves more values on each pass, and mostly
around a call to a block that is computed, as in `41-@`. `--emit-c FILE` shows
the C, with the position of each operation.

Every function is in the C twice. The first version takes all its values to be
small numbers, so it needs no reference counts and checks nothing but its
results. As soon as something does not fit in 63 bits it jumps to the same
operation in the second version, which handles everything, and that one goes
back at the start of a loop when all values are small again. The first version
also keeps the cell at MP in a variable, and the stack pointer and the top few
values where their number is not known. The second version of most blocks is a C function
of its own, which goes back to the first one by leaving what that needs and
returning. The first is then small enough for the C compiler to write it right where
it is called.

Texts and numbers of up to 127 bits do not fit in 63 bits, but the first version
can handle them where it sees them coming. A text is then a pointer and a length:
a line that is read, cut and compared is never copied. That also holds for a piece
that is only looked at while the text itself stays on the stack, as in `:3h$"the"=`,
which is not even counted, and for the first bytes as a number, as in `256%` or
`65536/`. So a program can keep a table as one long text, and `gzh$256%` reads any
byte of it at once. A product that is divided right after, as in `a*b+%`, is
computed on 128 bits.

Before that, `src/ranges.c` works out which numbers every value, cell and
position can be, for the program as a whole. Where a result always fits in 63
bits, a cell is always small or MP is always near cell 0, the test for it is
left out. With `PPMP_CFLAGS=-DPPMP_CHECK` a compiled program looks at run time
whether each of those proofs was right, and stops if not. A loop that divides a
number until nothing is left, as for its digits, can only make a few passes, so
what it adds up or multiplies on the way is proven to stay small too.

Blocks that call themselves, or each other, are followed level by level: first
down until no call is left, and then back up with what each level gives back. That
shows how many calls can wait at the same time and how large the results get, so a
function such as Fibonacci needs no test at all. If there are too many levels, or
no end is found, it only keeps what holds for all calls. An `if` with several
conditions put together with `&` and `|` counts for each of them.

A function that moves MP and uses the cells around it, as recursive ones do for
their own variables, looks once when it is called whether the lowest and the
highest of these cells are in the plain row of memory near cell 0. After that
none of them needs a test. For a cell that nobody can say anything about there is a
test each time, but how long that row is at least, the function looks up only once.
A number that is the same every time, such as a
limit in a cell that is stored once, becomes a constant in the C. And an `if`
with nothing in it but another `if`, as in `f{:5<{...}?}?`, is one jump, since
the processor is bad at guessing two of them. For an if-else with others inside that
only picks or computes a small number, as in `:"-"={$1_}{:"="={$2_}{48-};};`, all cases
are worked out and one is selected in the end, without any jump.

Some cells never get to the tape. If everything that ever uses a cell finds MP at
that one cell, as in `5tg` and `5ts`, and is a `g`, an `s` or the end of a loop
on the tape, then the cell is a C variable too. So a counter or a limit in a cell
costs no more than one on the stack. It goes back to the tape if the program also
uses it as one of a row, clears it with `x` or prints it with `W`.

Often there is another operation that computes where it goes, as in `:9+tg`, and
nobody can show that it never gets to that cell. If that does not look likely, since
it goes on from another place, the program counts on it and looks each time. As with
the guesses below it starts over if it was wrong. If only numbers
from 0 to 2^64 - 1 go in, as in many random generators and hashes, it is a plain
number of 64 bits. That can mostly be shown if there is an `& 0xFFFFFFFFFFFFFFFF`
right before the number is stored. With longer numbers, up to 127 bits, it is a
C variable of 128 bits. And with texts or any other values, it is a `Val`.

A result of which only the low bits count needs no test either. That is so for a
product or a sum before `%` with a power of two or `&` with a number from 0 up, as
in most hashes and random numbers: `31*+4294967296%`. There can be a `/` by
another power of two in between, and the `%` can be in a function that is called
next, or come after the end of the one with the product.

A `%` is a division, which is slow. But often its number is at most one step away from
the right range, as in `+1000000007%` when both numbers are below that already, or
`-1000000007%`. Where `src/ranges.c` can show that, one subtraction or addition is
enough, and loops along the tape do several of those in one instruction.

A long number has memory of its own. If a program takes it out of a cell, computes
with it and stores the result there again, as in `3tg7*3ts`, it changes in place and
nothing is copied. That is so with an `if` in between too, as long as every way
through stores the cell before anything reads it again.

A value is kept as twice its number, since the lowest bit tells small numbers from
large ones. That is just as fast for sums and comparisons, but a product, a
quotient or the position of a cell then takes a shift more. So the first version
can also keep a number as it is, in a variable of its own type, which `--emit-c`
shows as `i0`, `i1` and so on. Changing between the two takes one instruction. For
each function the compiler adds up what the operations cost in either form, with
more weight in loops, and takes the cheapest choice for all values together. Loops
over digits and bits gain most, at 10 to 15%.

The same proofs decide how large a cell is. If every number that a program ever
puts on the tape fits in 8, 16 or 32 bits, all its cells near cell 0 take that
little, and otherwise 64. Cells that are C variables do not count for this. 8 bits hold up to 127, 16 up to 32767
and 32 up to 2147483647, or half of that if a cell can be below 0. In a program with
threads the main tape and the tapes of the threads each have a size of their own, since
the main one often holds large sums, and that of a thread a table of small numbers. Code
that runs on both kinds of tape makes the two the same, if it uses cells. A result
of `%`, a comparison and a counter that goes up a known number of times are easy to prove.
So is that `b p + 1 - p / p *`, the first multiple of p from b on, is not below b.
A number that is read, or that depends on the cells it came from as in a sum,
mostly is not, and a `%` after it helps. Large tables then need less memory,
also of what `--max-memory` allows, and more of them is in the cache. The
interpreter always uses 64 bits. `ppmp build --emit-c` shows the size as `PPMP_CELL_BITS`,
or as `CELLS_MAIN` and `CELLS_THREAD`.

If some numbers have more than 62 bits, but all are from 0 to 2^64 - 1, the cells
hold these numbers as they are. That makes boards and tables of 64 bits about as fast as
in C, where each of them took memory of its own before. A program with threads cannot do that.

Calls are where a compiled program guesses. It counts on a block that the
program puts in a cell to stay there, as in `{...}5ts` and later `5tg@`, and on
a computed call to do to the stack what most blocks in its table do. So it can
call these blocks directly, or have a copy of a small one in place of the call.
A block that calls itself gets copies of itself inside, two deep.
If a guess turns out wrong, the program starts over in a version without
guesses. It gets the same random numbers and the input that was read so far, and
leaves out the output that is already written, so nobody can tell but by the
time it takes. This is why a compiled program keeps the input it has read. Set
`PPMP_CFLAGS="-O2 -DPPMP_TELL"` to have it say when it starts over.

A loop that goes along the tape in even steps gets a third version, a sweep. It
looks once, before it starts, at how many passes there will be, that all their
cells are in the plain row of memory near cell 0, and that no pass needs what
another one is about to store. Then it does up to 256 passes at a time: it reads
and computes first, and stores only if all values were small enough. Those are
simple C loops, which the C compiler turns into SIMD, with two cells in one
instruction on ARM. With smaller cells it is up to 512 passes with 32 bits, 1024
with 16 or 2048 with 8, and four, eight or sixteen cells in one instruction, if
what the passes compute fits in that too. If anything is unusual the ordinary loop goes on from where
the sweep was, and it always does the last pass. The loop can have ifs, sums,
counters in cells and more than one row, and loops of its own if they always
make the same few passes, but no input or output. In a thread it can also go along
the main tape with `R` and `K`. That is not so if only some passes use `K`, since it
would write to the other cells too, and those may belong to another thread.

Not all loops can do that: a pass may need what the one before it has stored, a
position may come from what is in a cell, or the values decide when the loop
ends. Then the sweep does the passes in order, one at a time. It still looks at
everything it can before it starts, and in a pass it looks at the values only
once, before it stores the first one. Its ifs are selections without a jump, so
it is not for loops with much to do in an if that is rarely taken, nor for those
where the next position waits for that choice, as in a binary search. Where
`src/ranges.c` shows that the ordinary loop needs no tests at all, that one is
mostly faster and there is no sweep in order.

## Running the start while building

Much of what a program does is the same every time: it makes a table, or puts
numbers in cells, before it reads anything. With `--precompute N`, `ppmp build` runs
the program for up to N steps, and the compiled one begins where that stopped:

```
ppmp build primes.ppmp --precompute 100M
```

It stops before the first `,`, random number or error, and only between two
operations that are not inside a loop or a block, so a loop runs as a whole or not
at all. The stack, the tape, the map, MP and the output so far go into the
compiled program. What it knows about the cells then holds for the rest of the
program: a modulus that was computed is as fast as one that is written as a number.
`ppmp` says how far it got.

This is what `constexpr` does in C++ and `comptime` in Zig, and like there one has to
ask for it. It makes building slower and the file larger, since a table is then
in the file. A program without input can run as a whole that way, which leaves only
its output, so none of the programs in `bench/` are built with it.

## Speed

A tape of 2^64 cells cannot be one piece of memory, so it is two things. Cells
from -16384 up are a plain row of memory, which grows with the cells in use.
Cells further away are in a hash table, alone or in groups of 32. A program
that keeps its lists near cell 0 and uses faraway cells as a map gets both.

Each slot of that table has a tag of one byte, taken from the hash. A search
compares eight tags at once and looks at a cell only if its tag fits, so finding
out that a cell is empty mostly takes the tags alone.

The map, for `G`, `S` and `A`, is a hash table of the same kind with each key
next to its value. It is the better place for values under keys that are far
apart, and for counting with texts as keys. Eight programs that used faraway
cells for this became 15 percent faster on average with it, from 9 percent slower
to 40 percent faster. For positions that are close together the tape is faster,
since it needs no search at all.

`bench/` has programs that measure speed:

```
python3 bench/bench.py old=../old/ppmp new=./ppmp         # compiled programs
python3 bench/bench.py --run old=../old/ppmp new=./ppmp   # ppmp run
python3 bench/bench.py --dir bench/more new=./ppmp        # more; also bench/tape and bench/calls
python3 bench/against_c.py new=./ppmp                     # the same programs in C
python3 bench/aoc2022/trials.py                           # Advent of Code 2022, against C
python3 bench/languages/compare.py                        # seven other languages
python3 bench/languages/progress.py                       # every version of PPMP so far
```

`bench/aoc2022/` has both parts of all 25 days of Advent of Code 2022, with the same method in
PPMP and in C. The puzzles and their inputs belong to their author and are not here:
`aoc_inputs.py` makes inputs of the same form, as large as the real ones or larger, and
`--inputs DIR` takes your own.

`bench/languages/` has nine programs in PPMP, C, Rust, Haskell, Java, C#,
JavaScript and Python. Each is there twice: in `idiomatic/` as one would normally write it, and
in `optimized/` written for speed. The script builds them, checks that all
answers agree and times them, in a few minutes.

A method that makes one of them faster goes into all the others too, unless it
makes them slower: when tuned, all of them sort by counting how often each value
occurs and make four random numbers at a time (Python 1024, in one long number), and
all but Java and Python find shortest paths by way of four towns at once.
One difference is left. PPMP has no built-in sort, so its ordinary
version has a quicksort written by hand, where the others call their library.

`progress.py` shows how PPMP got faster. It builds each version in
`progress/versions.csv` from its commit and times these programs with it, and
two more in `extra/`, beside the other languages. `build/progress/progress.html`
then has a graph for each program, and the programs in PPMP in color. For a new
version, commit it and add a line to `versions.csv`.

## Memory analysis

`ppmp build` warns on standard error about every loop whose memory grows on
each pass, and then builds the program as usual.

```
lines.ppmp:1:1: warning: memory grows on every pass
  [c:s^]
  ^ stores a value and moves MP up 1
```

`--explain-memory` adds a line for every loop and block, saying whether it is
bounded, grows or is unknown, and why:

```
factorial.ppmp:2:1: note: block 1 grows: calls itself through block 2 and still has work left to do, so every call waits for the next
factorial.ppmp:2:5: note: block 2 is bounded: a call leaves the stack height and MP where they were
```

The analysis runs the program on values that are either a known number or
"something that was made like this". It follows calls into blocks, including a
block number kept in a cell, and runs a loop pass by pass while its test is a
known number. A loop it cannot run to the end is answered from what one pass
does from any state a pass can start in.

## Terminal view

```
fib.ppmp   step 45   paused
-- code 1:15 -------------------------------------------------
1 0[:p10w:s+gz:]
              ^
-- stack ------------- memory  MP 0 --------------------------
 3  top                -1    0    1    2    3    4    5    6
 2                      0   [2]   0    0    0    0    0    0
-- output ----------------------------------------------------
0 1 1 2
-- prompt ----------------------------------------------------
> +                                                 preview: 5
```

Type a line of PPMP and press Enter to run it on the current stack and memory.
`.help` lists the commands and keys. Tab moves to the memory, where the arrows
scroll, `n` and `p` find cells in use, `d` switches between numbers, text and
hexadecimal, and Enter edits a cell.

Stepping back does not record every step. The session keeps snapshots of the
state, and gets to an earlier step by running again from the one before it.

## 3D visualizer

`make visualizer` writes `build/visualizer.html`. It is one file with
everything in it, so it can be opened from disk or put on any web host. It
needs a browser with WebGL 2 and asks the network for nothing.

Building it takes a `clang` that knows WebAssembly, with `wasm-ld` beside it
(LLVM from Homebrew has both, Apple's clang has not), and `bun`, and `npm`,
which fetches the packages the first time: three.js, React, Tailwind CSS,
Radix UI, TanStack Highlight and a few small ones. `make visualizer WASM_CC=...` names
another clang. The tests also need `node`.

The program is a keyboard, and each key has the colour of what it does. The
stack is a tower next to it, and the memory is a tape in a view of its own,
which can be pulled sideways. Values fly from one to the other.

The panels can be moved by their title, resized at the space between them,
closed, enlarged and hidden, also from the menu in each panel. The page
remembers the layout, and light or dark mode, in the browser.

A click on a key sets a breakpoint, and a click on a box or a cell shows
its value in full. Space plays and pauses, the arrow keys step forward and
back, and Home restarts. An edit to the program loads by itself.

Up to 30 steps a second every step is shown, one movement each. Above that the
scene shows the latest state in every frame. The page asks the worker for
steps and never the other way round, so a pause takes effect at once.

## Choices the specification leaves open

- **Calls in last place do not nest.** A call that is the last operation of
  its block replaces that block, so a block can call itself there any number
  of times. All other calls count towards the limit of 100,000 nested calls.
- **A number is checked to be a block only when it is called.** `0 99?` is
  fine, since nothing is called.
- **Threads.**
  - A thread is a call: it begins at depth 1 of the 100,000.
  - More than 16 MB of output from threads that are not first makes them wait.
- **Trace.** Positions on the tape are hexadecimal strings like values, since
  MP does not fit a JSON number either. `set` is `[cell, value]` and `clear`
  is `[first, last]`. `map` is `[key, value]`. The header is the first line and holds `file`, `seed`
  (a decimal string), `source`, `ops` (`line`, `col`, `text`) and `blocks`
  (`start`, `end`, as operation indexes).
- **Columns count characters**, not bytes, and only the first compile error
  is reported.
- **`x` with a count past the end of the tape** clears up to the last cell.
- A carriage return in source is whitespace, so files with Windows line
  endings work.
- **Memory analysis.**
  - A loop is run pass by pass for at most 10,000 passes. Longer loops still
    get a count if they count up or down in fixed steps to a known number, as
    in `1-:]` or `1+:101<]`.
  - A pass that moves MP and stores into cells it has read first, as in
    `[g1+s^ ...]`, is answered "unknown": those cells may be in use already.
    Only storing into cells the pass has not looked at is a warning.
  - A block that calls itself as its last step is treated as a loop, and can
    get the warning. One that calls itself with work left to do gets the note.
  - A loop or block met in several places gets the worst answer of them.
    One that is never reached is checked on its own, with nothing known about
    the stack and the tape.
  - `--explain-memory` writes `(from pass N on)` when the first passes of a
    loop do something else than the later ones.
- **Terminal view.**
  - `.quit` leaves, and so does Ctrl-D on an empty line. When the program
    waits for input, Ctrl-D ends the input instead.
  - `.input TEXT` adds TEXT and a newline. If the program was waiting for it,
    it goes on by itself.
  - `.undo` also takes back `.input`, `.reset` and `.seed`. It cannot go past
    a reload of the file.
  - `.reset` goes back to the start of the open file. The input will be read
    again, and blocks typed at the prompt stay.
  - `.break` alone lists the breakpoints, and giving one again removes it.
    `.step` does not stop at them.
  - Restarting after a save goes to the breakpoint for as many times as it had
    been reached. A program that had ended or failed runs to its end again.
    Lines typed at the prompt are gone after a restart, blocks included, so
    `.save` them first or use `.live keep`.
  - In keep mode a block number written out in the file, as in `1@`, still
    means the oldest block with that number. Pointers made with `{` are right.
  - `.run 10` runs at 10 steps a second, and `.run 0.5` takes a step every
    other second. While a program runs, `.run` with another speed changes it,
    and `.run` alone goes on as fast as it can.
  - The map is shown next to the memory once it has a key. `.map KEY` goes to a
    key, which can be a number or a text in quotes.
  - After a typed line, the cells the whole line changed are marked. After
    `.step` or `.run`, those the last step changed.
  - The view shows numbers longer than 4096 bits as `~2^n`, and keeps the last
    16 KB of the output.
  - The output shows the colors that a program sets with the codes of a
    terminal, such as `"\x1b[31m"w` for red. The visualizer does that too.
  - It reads the state from the interpreter it runs, and not from the JSON of
    `--trace`. The rules are in one place either way.
- **3D visualizer.**
  - The memory limit for a program is 256 MB.
  - One operation may take 3 seconds. Then it is stopped with the state intact,
    and playing on gives it four times as long.
  - The tower shows the top 10 values and says how many are below. The tape
    shows as many cells as fit, up to 40 on each side of MP. The newest 12 waiting calls have an arc.
  - Labels are numbers, texts or automatic. Automatic shows a value as text if
    it is at least 3 bytes that can all be read, so a number can happen to look
    like a text. A value that is clicked is shown as both.
  - A line sent while the program waits is added to the input, so a restart
    reads it again. The switch "Nothing more after this" says that no more will come.
  - Like the terminal view, it reads the state and not the JSON of `--trace`.
  - The map has a panel only if the program uses it, with up to 60 keys.
