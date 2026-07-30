# vax11-strip

Remove the symbol table (and, for a.out, the relocation) from a VAX object,
whichever personality wrote it, in place.

    vax11-strip [-d] [-x] file ...
      -d  discard only the debug information, keep the symbol table
      -x  discard local symbols, keep the globals (a.out only)

With no options it removes everything a finished program does not need to run.

**a.out — a header poke, not a truncation.** `a_syms`, `a_trsize` and `a_drsize`
are header fields, and everything after the text+data image is found through
them; the full strip zeroes those three and truncates at the end of data, so the
symbol table, string table and relocation fall off together. Because it never
reads a symbol it strips both a.out flavours (inline-name and string-table)
identically. A `0413` object keeps its 1024-byte text offset, and an
already-stripped file is left untouched.

**ELF — remove whole sections, move nothing loaded.** The static
`.symtab`/`.strtab` and the debug sections go and the section header table is
rebuilt around the gap, but nothing allocated is dropped or moved — the dynamic
`.dynsym`/`.dynstr` and `.rela.*` a shared object needs at run time all stay, and
the program headers are left exactly where they were. So a stripped binary is
smaller, symbol-free, and still runs — verified by running one under apsim. This
ELF removal is the same code `vax11-objcopy -S` uses (`../common/vaxelfstrip.h`),
so the two are byte-identical.

## Documentation

- **[User guide](docs/user-guide.md)** — the modes, what each removes for a.out
  vs ELF, what it reads, and examples.
- **[Design](docs/design.md)** — the a.out header rewrite and `-x` string-table
  renumber, the ELF section surgery and its "never move a loaded byte" rule, the
  shared-with-objcopy code, the option provenance, and how it is tested.

## Build and test

    make          # builds ../../bin/vax11-strip
    make check    # 12 checks: both a.out personalities, -x/-d, and ELF --
                  # stripped in place, readelf-clean, and run under apsim

Format detection and the header fields come from the shared `../common/vaxobj.h`;
the ELF section removal is `../common/vaxelfstrip.h`, shared with `vax11-objcopy`.
