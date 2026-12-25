# PPMP 2 language specification

Dec 22, 2026 · Øyvind

## Overview

PPMP is a stack language with two pointers: a **program pointer** into the code and a **memory pointer** into an endless row of cells. Every operation is a single character, and every value is a BigInt. Numbers, text and pointers to code are all the same kind of value.

This program prints a line of text:

```
"Hello World!\n"w
```

The string pushes one BigInt holding the whole text, and `w` pops it and writes it out.

PPMP 2 is designed to be compiled ahead of time. A program cannot change its own code or jump to a counted position.

## Execution model

A running program has six pieces of state:

| State | Starts as | Rules |
| --- | --- | --- |
| Program pointer (PP) | The first operation | Moves forward one operation at a time, except at `;`, `}`, `@`, `?`, `{`, `'`, `]` and `)` |
| Stack | Empty | Shared by the main program and all blocks |
| Memory | Every cell is 0 | Cells extend without end in both directions |
| Map | Every key has 0 | A key is any value, and equal values are the same key |
| Memory pointer (MP) | Cell 0 | Must fit in a signed 64-bit integer |
| Call stack | Empty | Holds return positions only, and programs cannot read it |

While `T` runs, each thread has a state of its own. See [Threads](#threads-1).

### Values

Every value on the stack or in memory is a signed integer of any size. There is no separate type for text, truth values or code:

- **Truth:** 0 is false and everything else is true. Comparisons produce 1 or 0.
- **Text:** a non-negative integer whose bytes are the characters.
- **Program pointer:** the number of a block. Blocks are numbered 1, 2, 3 and so on, in the order their `{` appears in the source.

### Memory use

A cell holding 0 takes no space, and a program cannot tell it from a cell that was never written. Storing 0 therefore frees whatever the cell held. Moving MP a billion cells away must not allocate the cells in between.

### End of program

The program ends when PP passes the last operation of the main program. Anything left on the stack is ignored.

## Source text

Source files are UTF-8 and end in `.ppmp`. Letters are case-sensitive.

| Element | Form | Meaning |
| --- | --- | --- |
| Number | One or more digits `0`–`9` | Pushes that number. `10` is ten, `1 0` is one and then zero |
| Number in another base | `0x`, `0o` or `0b`, then one or more digits | Pushes that number. `0xFF` is 255 |
| Text | `"..."` | Pushes the text as one BigInt |
| Operation | One character | See Operations |
| Function | `'name` or `'name{` | Calls the function, or makes it. See [Functions](#functions) |
| Whitespace | Space, tab, newline | Separates numbers and names, otherwise ignored |
| Comment | `#` to end of line | Ignored |

There are no negative literals, because `3-5` means 3, subtract, 5. Write `5_` for −5, where `_` flips the sign.

Any other character outside text and comments is a compile error. That catches typos and keeps unused letters free for later versions.

### Numbers in other bases

Hexadecimal, octal and binary numbers make it easy to see bits. `0b11110000&` keeps bits 4 to 7.

| Base | Starts with | Digits | The number 100 |
| --- | --- | --- | --- |
| Hexadecimal | `0x` | `0`–`9`, and `a`–`f` or `A`–`F` | `0x64` |
| Octal | `0o` | `0`–`7` | `0o144` |
| Binary | `0b` | `0` and `1` | `0b1100100` |

They can be of any length. A decimal digit that the base does not have, as in `0b12`, is a compile error.

A number takes every digit that follows, and some operations are hexadecimal digits too. So `0x41 a` puts the byte 65 in front of a text, while `0x41a` is the number 1050.

With no digit after them, `x`, `o` and `b` are operations as always, so `0o+` pushes 0, copies the value below it and adds. Before a number this needs a space: `0 o7` pushes 0, copies the value below it and pushes 7, while `0o7` is just 7.

### Escapes in text

| Escape | Byte |
| --- | --- |
| `\n` | Newline (10) |
| `\t` | Tab (9) |
| `\r` | Carriage return (13) |
| `\0` | NUL (0) |
| `\\` | Backslash |
| `\"` | Double quote |
| `\xHH` | The byte with that two-digit hex value |

Text may span several lines, and those newlines are part of it. A `#` inside text is an ordinary character.

## Operations

Each table shows the stack before and after, with the top on the right. A dash means nothing is taken or left. `cell` is the memory cell at MP.

### Math

| Op | Stack | Effect |
| --- | --- | --- |
| `+` | a b → a+b | Add |
| `-` | a b → a−b | Subtract |
| `*` | a b → a×b | Multiply |
| `/` | a b → a/b | Divide, rounding down |
| `%` | a b → a mod b | Remainder, with the same sign as b |
| `_` | a → −a | Flip the sign |

Division rounds towards negative infinity, so −7 / 2 is −4 and −7 % 2 is 1. This makes `%` safe for wrapping around a range. It always holds that a = b × (a/b) + a%b.

### Bits

| Op | Stack | Effect |
| --- | --- | --- |
| `&` | a b → a and b | 1 in every bit where both a and b have one |
| `\|` | a b → a or b | 1 in every bit where a or b has one, or both |
| `~` | a b → a xor b | 1 in every bit where a and b differ |

`12 10&` gives 8, `12 10|` gives 14 and `12 10~` gives 6. Shifts and masks are built from math:

| Wanted | Code |
| --- | --- |
| Shift left by 3 bits | `8*` |
| Shift right by 3 bits | `8/` |
| Keep the lowest 8 bits | `256%` |

Negative numbers behave as two’s complement with the sign bit repeated without end, so −1 is all ones. `1_5~` gives −6.

### Comparison

| Op | Stack | Effect |
| --- | --- | --- |
| `=` | a b → f | 1 if a equals b, else 0 |
| `<` | a b → f | 1 if a is less than b, else 0 |
| `>` | a b → f | 1 if a is greater than b, else 0 |
| `!` | a → f | 1 if a is 0, else 0 |

`=` also compares text. `<` and `>` compare numeric size, which is not alphabetical order.

### Random

| Op | Stack | Effect |
| --- | --- | --- |
| `u` | n → r | Random whole number from 0 to n−1, each equally likely |

n can be any size but must be at least 1. `6u1+` rolls a die.

### Stack

| Op | Stack | Effect |
| --- | --- | --- |
| `:` | a → a a | Duplicate the top |
| `$` | a → – | Drop the top |
| `z` | a b → b a | Swap the top two |
| `o` | a b → a b a | Copy the second value to the top |
| `r` | a b c → b c a | Bring the third value to the top |

### Memory

| Op | Stack | Effect |
| --- | --- | --- |
| `g` | – → cell | Push the cell |
| `s` | a → – | Store a in the cell |
| `x` | n → – | Clear n cells from MP upwards, setting them to 0 |
| `m` | – → MP | Push the position of MP |
| `t` | n → – | Move MP to cell n |
| `^` | – | Move MP up one cell |
| `v` | – | Move MP down one cell |
| `j` | n → – | Move MP by n cells, where a negative n moves it down |
| `J` | – | Move MP by the number in the cell, leaving the cell unchanged |

`x` always includes the cell at MP and never moves MP or the other cells. A negative n clears downwards from MP, and 0 clears nothing. `1x` does the same as `0s`.

`t` goes to a fixed cell from anywhere, so `100tg` reads cell 100. Text is a number too, so a short name can be a cell: `"root"t` goes to the cell named root. Names of up to 7 bytes always fit in MP.

`m` makes it easy to clear everything written since a certain point. Save the position with `m`, write any number of values with `s^`, then go back and clear them with `mo-ztx`.

### Map

| Op | Stack | Effect |
| --- | --- | --- |
| `G` | k → a | Push what the map has for the key k, or 0 if it has nothing |
| `S` | a k → – | Store a in the map for the key k, where 0 takes k out of the map |
| `A` | n k → a | Add n to what the map has for the key k, and push the sum |

The map is separate from the tape and does not use MP. A key can be a number of any size, also a negative one, or a text. `1"apple"A` counts one more apple and pushes how many there are now.

A program cannot list the keys. One that needs them later can keep them on the tape as well.

### Program

| Op | Stack | Effect |
| --- | --- | --- |
| `{` | – → p | Push a pointer to this block, then skip past its `}` |
| `}` | – | Return from the block |
| `@` | p → – | Call the block p |
| `?` | f p → – | If: call the block p if f is not 0 |
| `;` | f p q → – | If-else: call the block p if f is not 0, otherwise the block q |
| `[` | – | Start of a stack loop |
| `]` | f → – | Go back to the matching `[` if f is not 0 |
| `(` | – | Start of a memory loop |
| `)` | – | Go back to the matching `(` if the cell is not 0 |

### Text

| Op | Stack | Effect |
| --- | --- | --- |
| `,` | t u → tu | Join two texts, with u after t |
| `l` | t → n | Length of t in bytes |
| `i` | t → n ok | Read t as a whole number. ok is 1 if it was one, else 0 |
| `k` | t c → rest first | Split t at the first byte c |
| `h` | t n → rest first | Cut t after its first n bytes |
| `b` | t → rest c | Split off the first byte c |
| `a` | rest c → t | Put the byte c in front of rest |

### Input and output

| Op | Stack | Effect |
| --- | --- | --- |
| `w` | t → – | Write t as text |
| `W` | – | Write the cell as text |
| `p` | a → – | Write a as a decimal number |
| `P` | – | Write the cell as a decimal number |
| `f` | a d → – | Write a with a decimal point before its last d digits |
| `c` | – → t | Read a line as text |
| `C` | – | Read a line as text into the cell |
| `n` | – → a | Read a number |
| `N` | – | Read a number into the cell |

### Operating system

| Op | Stack | Effect |
| --- | --- | --- |
| `I` | … f → r | Call the system function that the text f names, with the values below f. See [Operating system](#operating-system-1) |

### Threads

| Op | Stack | Effect |
| --- | --- | --- |
| `T` | n p → – | Run the block p in n threads and wait for all of them. See [Threads](#threads-1) |
| `R` | n → a | Read cell n of the main tape |
| `K` | a n → – | Keep a in cell n of the main tape |
| `D` | a n → – | Add a to cell n of the main tape, with no other thread coming in between |

## Control flow

### Blocks and calls

A block is code between `{` and `}`. Reaching a block does not run it; it only pushes a pointer to it. `@` and `?` run it, and `}` returns to just after the call.

Blocks work on the caller’s stack, so arguments and results are simply values left there. A pointer kept in memory acts as a function, and a block can call itself through one.

An implementation must allow at least 10,000 nested calls.

### Functions

A function is a block with a name. `'gcd{ ... }` makes the function gcd, and `'gcd` calls it:

```
'gcd{ :{ zo% 'gcd }{$}; }
1071 462 'gcd p       # prints 21
```

It takes its values from the stack and leaves its results there, like every block. Making a function leaves nothing on the stack.

- **Names** consist of the letters `A`–`Z` and `a`–`z`, digits and `_`, and do not start with a digit. The `{` must follow at once, so `'gcd {` is a call and then a block.
- **Every name is known everywhere**, also before the place where its function is made. Two functions can therefore call each other. A name can be made only once.
- **As a value:** `{'gcd}` pushes a pointer to a block that calls the function. It can be kept in a cell or given to another function.

The compiler always knows which block a name calls, while a pointer in a cell can change at any time.

### Conditions

`?` pops the block and the value below it, and calls the block only if that value is not 0:

```
n:0<{_}?p        # absolute value
```

`;` is if-else. It pops two blocks and the value below them, and calls the first block if that value is not 0, otherwise the second:

```
n0<{"neg"w}{"pos"w};
```

The condition is popped before the block runs, so the block finds the caller’s own values on top of the stack. This leaves the larger of two numbers:

```
oo<{z$}{$};
```

An else-if is another `;` inside the second block:

```
n:0<{"negative"w}{
  :!{"zero"w}{"positive"w};
};$
```

The two blocks should change the stack height by the same amount. If they do not, the program still runs, but the compiler no longer knows the stack height after them.

### Loops

Both loops test at the end, so the body always runs at least once.

- `[...]` pops the top of the stack at the end of each pass, and repeats if it was not 0. End with `:]` to test a value and keep it.
- `(...)` repeats while the cell at MP is not 0. The cell is left as it is, and MP may have moved during the body.

To test before the first pass, put the loop in a block:

```
n:{[:p10w1-:]}?$     # count down from n, printing nothing for 0
```

### Nesting

`{}`, `[]` and `()` must be properly nested. `[{]}` is a compile error, and a loop cannot start in one block and end in another.

## Text as BigInts

Text is a number in base 256, with the first byte in the lowest digit. `"Hi"` is 72 + 105 × 256 = 26952, and a single character is just its byte value, so `"A"` is 65.

This gives text a few useful properties:

- `256%` gives the first byte and `256/` gives the rest. `b` does both at once.
- The empty text is 0, so loops over text end by themselves.
- `=` compares whole strings.

It also sets some limits:

- **Trailing NUL bytes disappear**, because they are leading zeros in the number. NULs elsewhere are kept.
- **Characters outside ASCII take several bytes.** `æ` is two, so `l` counts it as 2 and `b` splits it into two pieces.
- **Negative numbers are not text.** Using one with `w`, `W`, `,`, `l`, `i`, `k`, `h`, `b` or `a` is a runtime error.

`b` on empty text gives 0 and 0. `a` requires a byte from 0 to 255.

`,` works on any non-negative numbers, since they are all text. The length of the empty text is 0, and joining it to another text changes nothing.

### Text to number

`i` pushes the number and then 1. If the text is not a whole number it pushes 0 and 0, so bad input never stops the program. It ignores spaces, tabs, carriage returns and newlines around the number, and accepts a leading `-`.

| Code | Pushes |
| --- | --- |
| `"42"i` | 42 1 |
| `" -7\n"i` | −7 1 |
| `"0"i` | 0 1 |
| `"\n"i` | 0 0, a blank line |
| `""i` | 0 0, as at the end of input |
| `"12 34"i` | 0 0 |
| `"4x"i` | 0 0 |
| `"0x10"i` | 0 0, since it must be a decimal number |

Both values are always pushed, so the stack height stays known to the compiler. `i$` keeps only the number, but it also hides bad input. This loop adds up one number per line and stops at the first line that is not a number:

```
[cizg+s]gp
```

### Splitting text

`k` cuts the text at the first separator. The part before it ends up on top, the rest below it, and the separator itself is gone.

| Code | Pushes |
| --- | --- |
| `"2-4,6-8"","k` | `6-8` and then `2-4` |
| `"a,b,c"","k` | `b,c` and then `a` |
| `"abc"","k` | Empty text and then `abc`, since there is no separator |

The separator is one byte, from 0 to 255. `","` and `44` are the same value, so either can be written.

### Cutting text

`h` cuts at a position instead of a separator. The first n bytes end up on top, the rest below them.

| Code | Leaves on the stack |
| --- | --- |
| `"abcdef"2h` | `cdef` and then `ab` |
| `"abc"5h` | Empty text and then `abc`, since the text is shorter than 5 |
| `"hello"3h$256%` | The byte at position 3, counting from 0, which is `l` |
| `:l2/h` | The second half and then the first half of the text on top |

n must be 0 or more.

## Input and output

Programs read bytes from standard input and write bytes to standard output.

### Writing

`w` and `W` write the bytes of the text and nothing else. `p` and `P` write decimal digits, with a leading `-` for negative numbers. None of them adds a space or newline. Writing the text 0 writes nothing.

Output may be buffered, but it must be flushed before every read and when the program ends, including when it ends with an error.

### Decimals

PPMP has no floating-point numbers. Programs work with decimals by scaling: 3.33 is stored as 333 with two decimals, and `f` puts the point back when writing.

| Code | Writes |
| --- | --- |
| `333 2f` | 3.33 |
| `305 2f` | 3.05 |
| `5_2f` | -0.05 |
| `7 0f` | 7 |
| `10 100*3/2f` | 3.33, which is 10 / 3 to two decimals |

`f` writes exactly d decimals and never rounds. d must be 0 or more, and 0 writes no point.

### Reading lines

`c` and `C` read up to and including the next newline. A blank line is therefore 10, and 0 means the input has ended. The last line has no newline if the input has none.

### Reading numbers

`n` and `N` work in three steps:

1. Skip whitespace, including newlines.
2. Read an optional `-` and then one or more decimal digits.
3. If the next byte is a newline, consume it, so that a following `c` reads the next line.

At the end of the input they give 0. Anything else that is not a number is a runtime error.

## Random numbers

The same seed always gives the same numbers, in the interpreter and in compiled programs alike.

### Seed

The seed is a whole number from 0 to 2^64 − 1. Each run gets a new one from the operating system unless `--seed 42` sets it.

### Generator

The generator is SplitMix64, starting with the seed as its state. `u` uses it like this:

1. Let k be the number of bits in n − 1. If k is 0, the result is 0 and nothing is drawn.
2. Draw as many 64-bit numbers as k bits need. The first one drawn holds the lowest bits.
3. Keep the lowest k bits.
4. If the result is n or more, go back to step 2. This keeps every number equally likely.

This program rolls a die ten times. With `--seed 42` it prints 6, 4, 3, 5, 3, 6, 5, 6, 5, 3.

```
1[6u1+p10w1+:11<]
```

The numbers can be predicted from the seed, so `u` must not be used for passwords, keys or anything else that has to be secret.

## Operating system

`I` calls a function of the system’s C library by its name. It gives programs files, network connections and whatever else the system offers. This writes the path of the home folder:

```
"HOME" "getenv t:t"I w
```

The text in front of `I` holds the name of the function, and then one letter for each value it takes. It must be written right before `I`, since the compiler needs it to know how many values the call takes.

| Letter | The function gets | Taken from the stack |
| --- | --- | --- |
| `n` | A number | The number, which must fit in 64 bits |
| `t` | The address of a text, with 128 zero bytes after it | The text |
| `b` | The address of empty space, and its size as a second value | The size, from 0 to 2^30 bytes |

With `b` the function fills in a text. That text is pushed first and the result on top of it, so `1tg 4096 "read nb"I` leaves what was read and then the number of bytes.

A function can take at most 8 values, where `b` counts as two. Functions that take or return decimal numbers cannot be called.

### Results

The end of the text says what the function returns:

| Ending | Result | Example |
| --- | --- | --- |
| None | A signed 32-bit number, as most C functions return | `"close n"` |
| `:n` | A signed 64-bit number | `"lseek nnn:n"` |
| `:t` | A text, or 0 if there is none | `"getenv t:t"` |

If the function returns −1 and the system gives an error number, the result is that number below zero. `99 "close n"I` gives −9, because no file 99 is open.

### Rules for calls

- **Names are looked up first.** A function that the system does not have is a compile error.
- **Output is flushed before every call**, so whatever the function writes comes after it.
- **No call is made twice.** An implementation that runs a part of the program again, for example to step back, must reuse the earlier results.
- **Mistakes are not caught.** A wrong letter, or a size that is too small, can crash the program.
- **A web page has no operating system**, so `I` is a runtime error in the 3D visualizer.

### A small web server

This program accepts connections on port 8099 and answers every request with `Pong`:

```
2 1 0 "socket nnn"I 1ts                      # cell 1: the server
1tg 0xFFFF 4 1 4 "setsockopt nnntn"I $       # lets the program start again at once
1tg 0x0100007FA31F0210 16 "bind ntn"I $      # port 8099 on 127.0.0.1
1tg 16 "listen nn"I $
[
  1tg 0 0 "accept nnn"I 2ts                  # cell 2: the visitor
  2tg 4096 "read nb"I $$                     # the request does not matter
  2tg "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nPong\n" :l "write ntn"I $
  2tg "close n"I $
  2tg 0>                                     # go on until accept fails
]
```

The numbers a function expects depend on the system, and these are for macOS. On Linux the address is `0x0100007FA31F0002`, and `0xFFFF 4` becomes `1 2`.

## Threads

`T` runs a block many times at once, on all cores, and waits until every run has ended. Each run is a thread. This adds up the squares of 0 to 999:

```
1000{ :* 0D }T      # thread n adds n * n to cell 0
0tgp                # prints 332833500
```

A thread starts with its number, from 0 to n − 1, on a stack of its own. It also has its own tape, map and MP, which begin as at the start of a program. All of them are gone when the thread ends. If n is 0 or less, nothing runs.

The block must be written right before `T`, so that the compiler knows which code runs in threads. It can call a function, as in `100{'work}T`.

### The main tape

Threads share only the main tape, which is the tape of the main program. They reach it with `R`, `K` and `D`, which take the number of a cell and neither use nor move MP. Outside threads these work on the same tape as `g` and `s`. Here each thread reads what the main program left in cell 5:

```
7 5ts
3{ 5R+ p10w }T      # prints 7, 8 and 9
```

Any number of threads can add to the same cell with `D`, because no addition is lost. If a thread uses `R` or `K` on a cell that another thread changes, the result depends on which comes first. So each thread should keep its result in a cell of its own, and the main program puts the results together afterwards:

```
8{ 0 1000000[ z 6u5= + z 1-:]$ zK }T      # thread n counts its sixes in cell n
0 0[ :R r+ z 1+:8<]$ p                    # adds up the eight counts
```

A thread cannot wait for another one by reading a cell again and again, because threads may also run one after another.

### The same result each time

Apart from such shared cells, a program gives the same result however many threads run at once:

- **Output** comes in the order of the threads’ numbers. What a thread writes waits until all threads before it have ended.
- **Random numbers:** each thread has a generator of its own. `T` draws one 64-bit number s from the generator of the main program, even if no thread runs. Thread n starts with the state that SplitMix64 draws first from the state s xor (n × `0xD6E8FEB86659FD93` mod 2^64).
- **Errors:** if threads fail, the program ends with the error of the first one by number, after all output that comes before it.

### Rules for threads

- **No input and no threads inside threads.** A thread that reads input or uses `T` is a runtime error.
- **System calls do not wait for their turn.** What a function called with `I` writes can therefore come before the output of earlier threads.
- **The number at once is not fixed.** Compiled programs run one thread on each core, or at most as many as `--threads` says, and the others wait. So a program can ask for a million threads. The interpreter runs them one after another.
- **The views show one thread at a time.** The terminal view and the 3D visualizer show its number, stack, tape and map.
- **The memory limit** counts what all threads use together.

## Errors

Every error stops the program and goes to standard error as `file:line:column: error: message`. Compiled programs report the same positions as interpreted ones.

| Exit code | Meaning |
| --- | --- |
| 0 | The program reached its end |
| 1 | Runtime error |
| 2 | Compile error, so nothing ran |

### Compile errors

- Unknown character
- Digit that the base of a number does not have
- Unmatched or wrongly nested bracket
- Text without a closing quote
- Unknown escape in text
- Function that is called but never made, or made twice, or `'` without a name
- `I` without a text it can use right before it, or with a function that the system does not have
- `T` without a block right before it

### Runtime errors

- Too few values on the stack
- Division or remainder by zero, a random number from a range below 1, or a negative number of decimals
- Calling a number that is not a block
- Using a negative number as text, or cutting text at a negative position
- `a` or splitting with a byte outside 0–255
- Input that is not a number, for `n` or `N`
- MP moved outside the signed 64-bit range
- Calling the system on a web page, or with a number or a size outside its range
- Reading input or starting threads in a thread, or starting too many threads
- `R`, `K` or `D` with a cell outside the signed 64-bit range
- Too many nested calls, out of memory, or over the memory limit

A compiler may warn when it can prove that a runtime error will happen, but it must still build the program.

### One behaviour everywhere

For the same source, input and seed, the interpreter and a compiled program must give the same output, error message and exit code. Limits on call depth and available memory may differ, and so may the order in which threads change a cell they share and what `I` gets from the system.

## Memory management

Memory is freed as soon as nothing uses it, so PPMP needs no garbage collector.

### The tape

The tape is split into pages of 512 cells. A page is created the first time one of its cells gets a value other than 0, and freed when all its cells are 0 again. One empty page near MP is kept, so that moving back and forth over a page edge does not allocate and free repeatedly.

`x` works page by page and skips pages that do not exist. Its cost depends on the memory in use, not on n.

### The map

The map is a hash table with each key next to its value. It takes no memory until the first key is stored, and grows with the number of keys.

### Values

Small numbers are stored directly in the cell or stack slot. Larger ones live on the heap with a count of how many places use them, and are freed when that count reaches 0. Copying a long text with `:` or `g` only raises the count. A value cannot refer to another value, so there are no cycles for the count to miss.

### The tape as a second stack

| Code | Effect |
| --- | --- |
| `s^` | Push onto the tape |
| `vg0s` | Pop from the tape and free the cell |
| `vg` | Pop, but leave the old value in the cell |

The compiler should turn `g0s` into a move, so the value is not copied.

## Memory analysis

The compiler works out what one pass of every loop and one call of every block does to memory. It warns when memory grows on every pass:

```
lines.ppmp:1:1: warning: memory grows on every pass
  [c:s^]
  ^ stores a value and moves MP up 1
```

Warnings never change what the program does, and it is still built.

### What it looks for

| Growth | Example | Reported as |
| --- | --- | --- |
| The stack gets taller on each pass | `[c:]` | Warning |
| The tape is filled further on each pass | `[c:s^]` | Warning |
| A value is multiplied by itself or joined to itself, doubling its length | `[:*:]` | Warning |
| A block calls itself and still has work left to do | Factorial | Note |
| A number grows slowly by adding or by multiplying with another | Fibonacci | Note |
| Values are stored in the map under keys that may be new | `[c:1zA$]` | Note, as unknown |

Notes only show with `--explain-memory`. `--no-memory-warnings` turns the warnings off.

The loop in the first row keeps every line it reads. `[c:w]` writes each line and keeps nothing, so it uses the same memory however long the input is.

### Three possible answers

- **Bounded:** each pass leaves the stack height and MP where they were, or the number of passes is known.
- **Grows:** each pass adds a known amount.
- **Unknown:** the effect depends on values the compiler cannot see, such as `j` with a computed number or a call to a block it cannot identify.

No analysis can settle every program, so “unknown” is a normal answer and not a warning. `--explain-memory` lists the answer for every loop and block, with the reason.

### Faster code

Where the stack height is known at every point in a loop or block, the compiler can keep those values in ordinary C variables instead of on a stack.

### Limit while running

`--max-memory 512M` stops the program with a runtime error when it uses more than that. It works for both interpreted and compiled programs, and catches what the analysis cannot.

## Example programs

These double as the first test cases.

**Fibonacci**, one number per line, without end: 0, 1, 1, 2, 3, 5, 8 …

```
1 0[:p10w:s+gz:]
```

**Copy input to output**

```
(CW)
```

**Factorial**, for n ≥ 1. The block is stored in cell 0 and calls itself through `g@`. Prints 15511210043330985984000000.

```
{:1>{:1-g@*}?}s 25g@p
```

**FizzBuzz**, from 1 to 100

```
1[
  :3%!{"Fizz"w}?
  :5%!{"Buzz"w}?
  :3%!o5%!+!{:p}?      # print the number if neither matched
  10w
  1+:101<]
```

**Reverse text**, building the result in the cell. Prints `olleH`.

```
"Hello"[bgzas:]$gw
```

**Join two texts and count the bytes.** Prints `Hello World` and then `11`, on the same line.

```
"Hello ""World",:wlp
```

## Execution trace

The interpreter can report every step it takes. The terminal view and the 3D visualizer both read this trace, so neither needs its own copy of the language rules. Compiled programs do not produce one.

A trace starts with one header holding the source, the seed, the list of operations with their positions, and the start and end of each block. One JSON record per executed operation follows:

| Field | Meaning |
| --- | --- |
| `step` | Step number, starting at 1 |
| `op` | Index of the operation that ran |
| `next` | Index of the operation PP now points to |
| `pop` | How many values were taken off the stack |
| `push` | The values pushed, bottom first |
| `set` | The cell that was written and its new value |
| `clear` | The first and last cell cleared by `x` |
| `map` | The key that was written in the map and its new value |
| `main` | The cell of the main tape that `K` or `D` changed and its new value |
| `mp` | The new MP |
| `depth` | The new number of nested calls |
| `thread` | The number of the thread that begins, or null when the main program goes on |
| `out` | Bytes written, in hexadecimal |
| `error` | The message, if the program failed here |

`step`, `op` and `next` are always present, and the rest only when something changed. Values are hexadecimal strings, because JSON numbers cannot hold a BigInt.

Functions have operations that share a position. `'gcd` is two: the first pushes the pointer and the second calls it. The `}` of a function is two as well: a return, and one that drops the pointer where the function is made.

Threads run one after another in a trace. After a step with `thread`, all fields are about that thread, whose stack holds only its number. After null they are about the main program again, which is as it was at `T`, apart from the cells in `main`.

In the program `5:*p`, the multiplication is reported as:

```json
{"step": 3, "op": 2, "next": 3, "pop": 2, "push": ["0x19"]}
```

The interpreter must also be able to run a limited number of steps and then return, and to pause when it needs input. A browser cannot wait inside a running program.

## 3D visualizer

The visualizer is a web page, built with three.js, that shows a PPMP program running. The interpreter is compiled to WebAssembly and runs in a background worker, so the page needs no server.

### The scene

| Part of the program | In 3D |
| --- | --- |
| Code | A floor of tiles, one per operation or function name, laid out like the source lines |
| Blocks | Raised platforms on that floor, higher for each level of nesting |
| Program pointer | A light that moves from tile to tile and arcs over the floor on calls, returns and loops |
| Stack | A tower of boxes, each showing its value. It grows and shrinks as the program runs |
| Memory | A long row of columns extending both ways, with one column per cell |
| Memory pointer | A marker that slides along the row |
| Call depth | A trail of arcs back to each waiting call |
| Output | A text panel beside the scene, filled as the program writes |

Column and box size grows with the number of digits, not the value, so a 26-digit number still fits beside a 1. Negative values point down from the row. Labels shorten long numbers and can switch between number and text.

### How the boxes move

Every value is a box with its number or text on the front, so you can follow it from the moment it appears until it is used.

| What happens | What you see |
| --- | --- |
| A value is pushed | A box pops in on top of the tower, growing from nothing with a small bounce |
| A value is popped | The top box lifts off, shrinks and disappears |
| `+` `-` `*` `/` `%` `&` `\|` `~` and comparisons | The top two boxes merge, and the result pops out in their place |
| `_` | The top box flips over and shows the opposite sign |
| `,` | The two text boxes slide together end to end and become one longer box |
| `k`, `h` and `b` | The text box is cut in two, and the first part lands on top |
| `l` | The box is measured from end to end and turns into its length |
| `i` | The text box turns into its number, and a green 1 or red 0 pops in on top |
| `u` | The top box tumbles like a die and lands showing the result |
| `:` and `o` | A copy slides out of the original box and lands on top |
| `z` and `r` | The boxes trade places |
| `s` | The top box flies to the cell at MP and becomes its new value |
| `g` | A copy flies from the cell to the top of the tower |
| `x` | The cleared columns sink into the floor, one after another from MP |
| `G`, `S` and `A` | The key and the value fly to the map panel, and a result flies back from it |
| `R`, `K` and `D` | The value flies from the cell of the main tape or to it. In a thread that tape is out of sight, so the box just appears or fades away |
| `w`, `p` and `f` | The top box flies to the output panel and turns into text |
| `@`, `?` and `'name` | The pointer box flies to the block it names, and that platform lights up |
| `;` | The chosen pointer box flies to its block, and the other one fades away |

### Controls

- Edit the source, choose an example program and enter input
- Play, pause, step forward, step back and restart
- Set the speed, from one step at a time to as fast as possible
- Click a tile to set a breakpoint, or click a value to read it in full
- Orbit and zoom freely, or let the camera follow the program pointer

If the program needs input and none is left, it pauses and asks for more.

### Keeping it smooth

- **High speed:** once steps outnumber frames, the scene jumps to the latest state instead of animating each step.
- **Large programs:** only the top of the stack and the cells near MP are drawn in detail.
- **Stepping back:** the page saves the full state at intervals and replays forward from the nearest one.
- **Endless programs:** output and history keep only the most recent part.

The page should also respect the reduced-motion setting, and never use colour alone to carry meaning.

## Command line

One program, `ppmp`, runs, compiles and explores PPMP code.

| Command | Does |
| --- | --- |
| `ppmp` | Opens the terminal view, empty |
| `ppmp file.ppmp` | Opens the terminal view on a file |
| `ppmp run file.ppmp` | Runs a file in the interpreter |
| `ppmp build file.ppmp` | Compiles to a program named `file`, or another name with `-o` |

`ppmp build` needs clang or gcc installed.

| Option | Works with | Does |
| --- | --- | --- |
| `--seed 42` | run, terminal view, compiled programs | Sets the random seed |
| `--max-memory 512M` | run, terminal view, compiled programs | Stops the program if it uses more |
| `--threads 4` | run, compiled programs | Runs at most that many threads at once, instead of one on each core |
| `--explain-memory` | build | Shows the memory analysis for every loop and block |
| `--no-memory-warnings` | build | Hides memory warnings |

The first line of a script can be `#!/usr/bin/env -S ppmp run`, which PPMP reads as a comment. The file can then be run directly on Linux and macOS.

## Terminal view

The terminal view is the technical counterpart to the 3D visualizer: a full-screen prompt where the code, stack, memory and output are always visible. `ppmp` opens it empty, and `ppmp fib.ppmp` opens it on a file.

```
fib.ppmp   step 45   paused
-- code ------------------------------
1 0[:p10w:s+gz:]
              ^
-- stack -----------  memory ---------
 3  top               -1   0   1   2
 2                     0  [2]  0   0
-- output ----------------------------
0 1 1 2
-- prompt ----------------------------
> +                       preview: 5
```

### The prompt

A line of PPMP runs as soon as you press Enter, on the current stack and memory. State carries over from line to line.

- **Live preview:** the resulting top of the stack shows while you type. The preview runs on a copy, stops after a limited number of steps and never reads input or calls the system.
- **Functions:** a line can call the functions of the file and of earlier lines.
- **Undo:** `.undo` takes back a whole line, including its changes to memory.
- **Errors are harmless:** if a line fails, the state returns to what it was before the line.
- **Several lines:** an open bracket or quote continues on the next line until it is closed.
- **Endless loops:** Ctrl-C pauses the program with its state intact, and `.run` carries on.

### Navigating the tape

The memory window moves independently of MP, so you can look around without affecting the program.

- Scroll with the arrow keys, or jump to a cell with `.goto 100`
- Jump to the next or previous cell that is not 0
- Follow MP with `.follow`
- Show cells as numbers, text or hexadecimal
- Edit a cell in place, which `.undo` can take back
- See which cells the last step changed

### No reloading

The open file is watched, and saving it in any editor updates the session at once. There are two modes:

| Mode | On save |
| --- | --- |
| `.live restart` (default) | Runs the new version from the start with the same input and seed, and pauses at the same step or breakpoint |
| `.live keep` | Keeps the stack and memory, loads the new code and waits for `.run` |

If the new version has a compile error, the session shows it and keeps the last working version.

In keep mode, and for blocks typed at the prompt, new blocks get the next unused numbers. Older blocks stay callable, so pointers already on the stack or in memory never end up pointing at the wrong code.

### Commands

Commands start with `.`, because `:` is already an operation. PPMP will therefore never use `.` as an operation.

| Command | Does |
| --- | --- |
| `.open file` | Open and watch a file |
| `.run` | Run until a breakpoint, an error or the end |
| `.step` and `.back` | One step forward or back. `.step 50` takes fifty |
| `.break 3:14` | Pause at that line and column |
| `.goto n` | Show cell n |
| `.map key` | Show what the map has for the key |
| `.follow` | Keep the memory window on MP |
| `.input text` | Add text to the program’s input |
| `.seed` | Show the seed. `.seed 42` sets it and restarts the program |
| `.undo` | Take back the last line or edit |
| `.reset` | Clear the stack, memory, map and output |
| `.save file` | Write the lines entered so far as a program |
| `.help +` | Explain an operation |

Stepping back and `.undo` also rewind the random generator, so running the same steps again gives the same numbers. Results of `I` are remembered, so those steps do not call the system again. `.undo` and `.reset` close the files and connections that the undone steps opened, but take back nothing else that the system did.

Both views use the same interpreter and the same trace, so they always show the same steps.

## Differences from the original PPMP

PPMP 2 does not run original programs unchanged.

| Original | PPMP 2 |
| --- | --- |
| `e` and `E` edit the program | Removed |
| `<` and `>` jump by a number | Less than and greater than |
| `d` duplicates the cell | Removed, because `g` covers it |
| `]` keeps the value it tests | Pops it |
| `"` pushes one value per character | Pushes the whole text as one BigInt |
| `w` and `W` write one character | Write the whole value as text |
| `c` and `C` read one character | Read a line |
| Each digit is its own number | Digits together form one number |
| – | New: `=` `!` `&` `\|` `~` `_` `o` `r` `x` `m` `t` `G` `S` `A` `u` `f` `,` `l` `i` `k` `h` `a` `b` `{` `}` `@` `?` `;` `#` `'` `I` `T` `R` `K` `D` |
