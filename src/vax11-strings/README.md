# vax11-strings

Printable strings from a VAX object, taken from the sections that actually hold
them rather than from the whole file.

    vax11-strings [-adfo] [-n LEN] [-LEN] [-t d|o|x] file ...
      -a  scan the whole file (a bare - means the same)
      -d  only the data section
      -n  minimum run length (default 4); -LEN is the same
      -t  print the offset in decimal, octal or hex
      -o  print the offset in octal (same as -t o)
      -f  print the file, and archive member, on each line

**Why the format matters.** A plain byte scan of an object is mostly noise — an
object's *symbol table is a dense block of printable names*, so a whole-file scan
reports every function and variable as though the program contained it as a
string. So the default reads the header and scans only what gets **loaded** —
text and data — skipping the symbol table, string table and relocation; `-a`
restores the whole-file scan. Both a.out flavours and ELF are detected, and on
real VAX ELF binaries the output is byte-identical to the host's own GNU
`strings`.

## Documentation

- **[User guide](docs/user-guide.md)** — the narrow default and why, the options,
  what it reads, and examples.
- **[Design](docs/design.md)** — the region choice (a.out header fields vs ELF
  `SHF_ALLOC`), the scan, archive walking, the option provenance across the BSD
  releases, and how it is cross-checked against the host.

## Build and test

    make          # builds ../../bin/vax11-strings
    make check    # 12 checks: both a.out personalities, all four archive
                  # layouts, and ELF cross-checked byte-for-byte against the
                  # host strings (default, -a, -f)

Format detection and the loaded-region locations come from the shared
`../common/vaxobj.h` reader; the region choice, the scan, and the archive walk
live in `strings.c`.
