# vax11-cpp

The C preprocessor the VAX pcc was built against — John Reiser's `cpp` (1978),
the **pre-ANSI** one — as a cross preprocessor.

    vax11-cpp [-C -P -R -M] [-Dname[=def]] ... [-Uname] ... [-Idir] ...
              [-nostdinc] [--std=RELEASE] [infile [outfile]]

**It is pre-ANSI on purpose.** `#x` does not stringify and `a##b` does not paste
— both pass through as punctuation — because that is the contract `vax11-pcc`
compiles against. This is a faithful port of the 4.4BSD `old/cpp` (SCCS 1.22);
the changes from it are only what makes it *cross* and a couple of documented
fixes.

- **A cross preprocessor.** It searches the **target** tree for headers
  (`VAX11_INCLUDE`), not the host's `/usr/include`, whose word sizes and struct
  layouts are the wrong machine's. It predefines the classic **`unix`** and
  **`vax`** (plus `__LINE__`/`__FILE__`); other feature macros come from the
  target headers or `-D`.
- **`--std=RELEASE`** selects the one behaviour that moved across the releases:
  whether an unterminated conditional at end of input is an error. The check
  first shipped in **4.2BSD**, so it is on by default and the pre-4.2/AT&T
  universes (`sys3`, `3bsd`, `bsd41`, `svr2`, `v10`, …) turn it off. The same
  era can be named as a **universe** — `--universe=`/`-u`, or the
  `VAX11_UNIVERSE` that `vax11-universe` exports and `vax11-cc` passes down — so
  a configured universe reaches cpp with no flag.
- **The `#if` parser is authentic.** `cpy.c` is generated from `cpy.y` by a
  period BSD `yacc` run under `vax11-apsim`, not the host bison — and committed;
  the Makefile builds it directly and refuses to let the host yacc overwrite it.

## Documentation

- **[User guide](docs/user-guide.md)** — the options, what is predefined, the
  cross-include path, and `--std`.
- **[Design](docs/design.md)** — why it stays pre-ANSI, the cross-preprocessor
  changes, the period-yacc parser, the `--std` era boundary, and the character
  tables.
- **[README.orig](README.orig)** — Reiser's original documentation, kept verbatim.

## Build and test

    make          # builds ../../bin/vax11-cpp (compiles the committed cpy.c)
    make check    # 16 checks: the pre-ANSI contract, macros, conditionals,
                  # -D/-U/-I, the COFF regression, and the --std era boundary

The preprocessor is `cpp.c`; the `#if` parser is `cpy.c` (from `cpy.y` via a
period yacc under apsim); `yylex.c` is its lexer and `chartab.h` its shared
character tables.
