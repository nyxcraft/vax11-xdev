# vax11-as

The VAX-11 assembler — Berkeley's 4.1BSD-lineage `as` (SCCS `asmain.c` 4.8
8/20/80) — as a host cross-assembler, with the full VAX ISA and bit-exact
softfloat.

    vax11-as [-o outfile] [--std=ERA | -u ERA] [-melf] [-J -R -L -W -a n]
             [-M octal] [-C] [--stats] file ...

It reads VAX assembly and writes a VAX a.out object (or ELF32-VAX with `-melf`).

**Byte-faithfulness is the whole point.** The object `as` emits for a given era
is meant to be the same bytes the period assembler produced — the magic, the
data-page rounding, the symbol-table layout, the floating-point quirks — so the
test suite decodes the object field by field rather than diffing text, and the
goldens are descriptive (they lock in the measured behaviour, oddities included).

- **Full ISA + softfloat.** Every VAX instruction and addressing mode, G/H
  floating and the vector unit (from the shared `../common/instrs` tables), and
  an all-softfloat core (`vaxfp.h`) so the host's floating point never leaks into
  a VAX object.
- **`--std=ERA` reproduces an era's object, byte for byte.** The a.out magic,
  rounding, symbol shape and float quirks a given release produced, selected by a
  **measured** era→gate table (the "as-variance study"). The default is the one
  universal format the toolchain links; `--std` is the opt-in for era-exact
  reproduction. Era names resolve through the shared universe table, so `--std`
  spells the eras the same way `vax11-ld`/`cpp`/`apsim` do (`4.2`, `v7`, `tahoe`,
  `ucb`, `ult`, … all work).
- **The format is not the environment.** `as` owns the *object-format* axis only,
  and explicitly: it emits universal objects whatever `$VAX11_UNIVERSE` says
  (that is the shared *runtime* era, which belongs to `ld`'s `__univ` and to the
  native executable format `ld` writes). Universal by default, era-exact on
  request.

## Documentation

- **[User guide](docs/user-guide.md)** — the options, `--std`, and the output
  formats.
- **[Design](docs/design.md)** — the two passes and the span-resolver, the a.out
  writer and ELF conversion, the measured `--std` gate model, and where `as` sits
  in the two-axis universe design.

## Build and test

    make          # builds ../../bin/vax11-as
    make check    # the golden suite: decodes each object field by field, plus
                  # the universe/--std and alias-parity checks (79 cases)

The driver and a.out writer are `asmain.c`; the lexer `asscan.c`, the grammar
`asparse.c`/`aspseudo.c`, expressions `asexpr.c`, symbols `assyms.c`, branch
spans `asjxxx.c`, and encoding `ascode.c`. The instruction set is the shared
`../common/instrs` tables; VAX floating point is `../common/vaxfp.h`.
