# vax11-c2

Berkeley's **`c2`**, the C object-code improver — the peephole optimiser the
compiler runs as its `-O` pass (`c20.c` 4.12, `c21.c` 4.35, `c22.c` 4.3, the
CSRG-final line).

    vax11-c2 [-i] [-f] [-b] [-r] [infile [outfile]]

It reads the VAX assembly the compiler produced and writes tighter VAX assembly;
`vax11-cc` pipes it between the compiler and the assembler:

    cpp → ccom (vax11-pcc) → c2 → as → ld

It is not a code generator — it only rewrites what is already there — so the one
thing that matters is that the result **computes the same answer**, which the
tests check by running it.

- **What it does.** Tracks what each register holds and deletes redundant loads;
  reverses tests to fall through; threads jumps; and turns a counted loop into
  the VAX's own `aoblss`/`sobgeq` add-one-and-branch (the headline win).
- **Two era-flavoured knobs, both about safety — not the object.** `-b` restores
  the `bit`→`JBC/JBS` transform CSRG disabled after it trapped the kernel
  (a memory bit test can reach into the next page); it is **off by default**.
  `-r` drops c2's `sob`/`aob` distance guard, which is on because `vax11-as`
  reports "Branch too far" rather than relaxing an out-of-range loop instruction
  the way Quasijarus's assembler did.
- **Universe-neutral, by construction.** c2 rewrites VAX assembly into VAX
  assembly using only base-ISA instructions valid on every VAX and in every era.
  It carries no magic, symbol format or `__univ` — those are `as`'s (`--std`) and
  `ld`'s (`__univ`, native format) downstream — so it reads no `$VAX11_UNIVERSE`
  and needs no `--universe`, and the same optimised program runs identically
  under 32V, System III or 4.3BSD. That is the whole result of a universe audit
  of c2: there is no era axis to get right.

## Documentation

- **[User guide](docs/user-guide.md)** — the options (`-i`/`-f`/`-b`/`-r`) and
  what each does.
- **[Design](docs/design.md)** — the `c20`/`c21`/`c22` split, the peephole
  passes, the two era-flavoured knobs, and why c2's output is era-neutral.

## Build and test

    make          # builds ../../bin/vax11-c2
    make check    # 12 checks: seven compile-optimize-run-compare (same answer
                  # as without c2), plus the loop rewrite, the -b decision, the
                  # sob/aob guard, and universe-neutrality across 32v..net2

The driver is `c20.c`; the transformations `c21.c`; the branch/opcode tables
`c22.c` + `instrs.c2`.
