# vax11-addr2line

An address to a function, and to a source line where the object still says one —
for both a.out flavours and ELF32-VAX.

    vax11-addr2line [-e file] [-f] [-a] [-C] [addr ...]
      -e file   the object to consult (default a.out)
      -f        print the function name too
      -a        echo the address first
      -C        accepted and ignored (nothing here is mangled)

**Debug information is where the personalities diverge most** — they keep it in
*different places*, not merely encode it differently:

| | a.out | ELF |
|---|---|---|
| line format | **stabs**, in the symbol table | **DWARF**, in `.debug_line` |
| so | the table `nm` reads has the answer | a separate decoder is needed |

- **The function is answered always.** It is the nearest text symbol at or below
  the address, which needs no debug info — a.out by `N_TEXT`, ELF by *any symbol
  in an executable section* (so `_init`/`_fini`, which are `STT_NOTYPE`, are
  attributed correctly, matching `nm`).
- **The line comes from stabs for a.out** (`N_SO` names the file, `N_SLINE`
  carries a line and its address). **DWARF is not decoded**; a file that has
  `.debug_line` is told so rather than fed a bare `??:0`. No ELF binary in the
  reference sets carries *any* line information anyway — their debug data lives in
  separate files named by `.gnu_debuglink` — so the function is what an address
  lookup on them can offer.

## Documentation

- **[User guide](docs/user-guide.md)** — the options, what it can tell you, and
  examples.
- **[Design](docs/design.md)** — the symbol lookup (and the `_init`/`_fini` fix),
  the stabs line decoding, why DWARF is declined, and the testing.

## Build and test

    make          # builds ../../bin/vax11-addr2line
    make check    # 8 checks: function attribution (incl. the STT_NOTYPE case),
                  # the stabs line lookup, and honest "no line" answers

The symbol classification goes through the same `vo_typechar_elf_sec` reader
`vax11-nm` uses, so the enclosing function agrees with `nm`.
