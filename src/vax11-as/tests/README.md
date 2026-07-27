# vax11-as regression suite

Golden-file tests for the assembler. They exist so the 1980 sources can be
refactored with some confidence: the object bytes, the diagnostics and the exit
status are all pinned, so a change that alters any of them has to be noticed and
justified rather than discovered later by a guest binary that misbehaves.

```
./run.sh                  run everything
./run.sh expr jxxx        run named cases
./run.sh --regen [name]   re-bless goldens after an intended change
AS=/path/to/vax11-as ./run.sh
```

Also reachable as `make -C src/vax11-as check`, and from the top-level
`make check`.

## How a case works

A case is `cases/NAME.s` plus an optional `cases/NAME.flags` holding one line of
extra assembler flags. The runner assembles it, then writes

- the exit status,
- the flags used,
- the diagnostics (stdout and stderr together),
- and the object file decoded by `asdump.py`

into one text blob and diffs it against `golden/NAME.txt`.

The object is decoded rather than hexdumped whole, so a failure names the thing
that moved — `a_text 40 -> 44`, or a relocation record that changed from
`local` to `extern` — instead of showing a hex diff that shifted by two bytes.
Segment contents are still shown as hex, because for an assembler the bytes are
the product.

`asdump.py` needs python3. Nothing else in the build does; if that is a problem
the decoder is the only piece that would need rewriting.

## The goldens are descriptive, not prescriptive

They record what this assembler does **today**. A passing suite means behaviour
has not changed; it does not mean the behaviour is correct 4.1BSD. Several
goldens deliberately capture things that are odd but long-standing — `.org`
exiting nonzero on an "absolute origins" caution, `movl r0[r1],r2` reporting
"Too few arguments" rather than "indexing the register file", `a-(b-2)` being a
syntax error because `(` after an operator starts a register displacement.

When a change is intended, `--regen` and then **read the diff**. That diff is
the review artifact; a golden updated without looking at it is worse than no
test.

## What is covered

| area | cases |
|---|---|
| data directives | `dir-data`, `dir-string`, `dir-org` |
| symbols | `dir-sym`, `err-redef`, `err-lsym` |
| debugger records | `dir-stab` |
| floating point | `dir-float`, `dir-gh-float`, `dir-quad-int`, `dir-quad-float` |
| operand encoding | `addressing`, `instr-classes` |
| expressions | `expr`, `locallabels` |
| branch expansion | `jxxx`, `jxxx-jmp`, `err-branchfar` |
| segments | `segments` |
| scanner | `scan-cpp`, `scan-strings`, `bulk-tokens` |
| era presets | `std-*` — one source under all nine `--std` values |
| flags | `flag-*` — `-J -a0 -a4 -L -R -d1 -d2 -W -V -M -C --stats` |
| error paths | `err-*` |
| source-path length | see the `aspath` check in `../../vax11-apsim/tests/run.sh` |

Line coverage of the assembler's own sources went from 56.4% to 84.7% when this
suite was added (the pre-existing coverage came only from the `.s` files the
simulator suite happens to assemble).

## Known gaps

- **`bwrite`'s large-block path (`asio.c`) is unreachable.** It handles a single
  write of `>= BUFSIZ`, but the biggest write `as` ever issues is a full
  relocation buffer at `NRELOC * 8 == 8176` bytes, just under `BUFSIZ` 8192.
  Everything else — `.ascii` runs, `.fill` values, symbol names — is at most a
  few hundred bytes. The branch is inherited from the shared BSD block-I/O
  library. It cannot be covered without changing the assembler, so it is left
  uncovered on purpose.
- **`vaxatof.h`** (the pre-4.0 `atofo.s` float engine) is only entered for float
  literals under `--std=32v`/`bsd3`; `std-32v.s` and `std-bsd3.s` exercise it,
  but not across the range of exponents where the two engines differ.
- **`#ifdef DEBUG` and `#ifdef VMS` blocks** are not compiled in a normal build,
  so they are neither covered nor counted.
- The suite checks that `as` produces the same bytes, not that the bytes are
  what a real 4.1BSD `as` produced. The simulator suite next door is the closer
  thing to that: it runs the assembled output.
