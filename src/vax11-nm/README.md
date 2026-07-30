# vax11-nm

Lists the symbols in a VAX object, or in every member of an archive, whichever
personality built it.

    vax11-nm [-agnoprux] file ...

Reads both a.out flavours (the pre-4.0 form with inline names and the 4.0-and-
later form with a string table) and ELF32-VAX, detecting which it is looking at
rather than being told, and prints one line per symbol in the familiar `nm(1)`
style. Output is a single GNU/BSD-compatible format for every universe; on real
VAX ELF files it is byte-identical to the host's own GNU `nm`.

## Documentation

- **[User guide](docs/user-guide.md)** — synopsis, the output format, the a.out
  and ELF type-letter tables, the options, and examples.
- **[Design](docs/design.md)** — the two-look-alike-a.out-formats problem, the
  shared `vo_*` reader, how the type letter is assigned (including the weak
  `V`/`v` distinction and the `N_FN` and `?` fixes), the archive walk, the
  universal-output choice, and how it is tested.

## Build and test

    make          # builds ../../bin/vax11-nm
    make check    # 11 checks: both a.out personalities, all four archive
                  # layouts, and ELF cross-checked against the host nm

The symbol reader and the type-letter logic live in `../common/vaxobj.h`, shared
with `size`, `strip`, `objdump`, `lorder`, and `ranlib`; `nm.c` itself is option
handling, filtering, sorting, and formatting over what that reader returns.
