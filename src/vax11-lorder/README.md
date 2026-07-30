# vax11-lorder

List the dependencies among VAX object files as pairs for `tsort(1)`, so an
archive's members can be ordered for a linker that makes a single sequential
pass.

    vax11-lorder file ... | tsort

**Why it exists.** A linker with a symbol index does not care about member order
— `vax11-ld` reads `__.SYMDEF` and re-sweeps without one. The **period linkers**
do: System III's `ld`, and the V7 and 32V ones, make **one pass** over an archive
and pull a member only if something is still undefined when they reach it, and
their old 16-bit archives have nowhere for an index — so *the order of the members
is the dependency information*. `lorder | tsort` is how those archives are built
to link under `vax11-apsim`; it is what the original build scripts call by name.

Output is pairs: `file file` (so an object nothing needs still survives `tsort`)
and `a b` (`a` references a symbol `b` defines, so `a` must precede `b`).

- **Definitions**: a global in text (T) or data (D) — the letters BSD's `lorder`
  matched — plus, for ELF, read-only data (R) and small data (G), as NetBSD's
  matches. A **reference** is an undefined global (U); a **common** symbol (C) is
  tentative storage, not a definition, and creates no edge.
- **Formats**: both a.out flavours and ELF32-VAX, and every archive personality —
  read directly through the shared `../common/vaxobj.h`, with no `nm`/`sed`/`sort`/
  `join` pipeline. (The 4.4BSD shell port that used to sit here has been removed.)

`tsort` is target-independent (pure text processing), but it is provided as
[`vax11-tsort`](../vax11-tsort/) so the pipeline is self-contained; `lorder` is
the half that has to read VAX objects.

## Documentation

- **[User guide](docs/user-guide.md)** — the output, what counts as a definition,
  why member order matters, and examples.
- **[Design](docs/design.md)** — the reference→definition graph, the per-format
  definition letters, reading objects instead of driving `nm`, and the testing.

## Build and test

    make          # builds ../../bin/vax11-lorder
    make check    # 8 checks: the tsort order property, the common-symbol and
                  # ELF-rodata rules, System III inline names, and archives

The symbol classification goes through the same `vo_typechar` reader `vax11-nm`
uses, so `lorder`'s idea of a definition is `nm`'s.
