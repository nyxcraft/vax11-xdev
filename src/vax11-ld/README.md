# vax11-ld

The VAX-11 linker — resolves symbols across objects and archives, lays out the
segments, applies relocations, and writes an executable, a relocatable object, or
a shared library.

    vax11-ld [-o out] [-e sym] [-N|-n|-z] [-r] [-s] [--universe=ERA]
             [-L dir] [-l lib] [-shared -soname name -dynamic-linker path]
             file ...

It reads VAX **a.out** (both the pre-4.0 inline-name and the 4.x string-table
nlist shapes) and **ELF32-VAX**, and writes the target universe's native format.

- **The pc-relative trap defines it.** The pc bias is already in the addend, so
  relocation subtracts the distance a segment *moved*, not the location's
  address — get it subtly wrong and the file links, disassembles, and *then*
  crashes. Every functional test therefore ends by **running** the image under
  `vax11-apsim`, not inspecting its bytes.
- **A native executable from universal objects.** Inputs are one universal format
  and carry the era only as the `__univ` value ld stamps (the one `vax11-libc`
  dispatches on it at run time); `--universe=ERA` then converts the *executable*
  to that era's native a.out — magic, data page, and symbol shape — so
  `--universe=32v` yields a real 32V `0410` binary, and `--universe=openbsd` a
  real `MID_VAX`-tagged one (text at `0x1000`, the header mapped in). Era names
  resolve through the shared table, so every alias the toolchain takes works here.
- **ELF, static and dynamic.** Static ELF32-VAX links to an `ET_EXEC`; and the
  full dynamic path is implemented — `-shared`/`-soname`/`-dynamic-linker`,
  `PT_DYNAMIC`, a symbol hash, `.got`/`.plt`, the four VAX dynamic relocations,
  copy relocations, W^X, and the `ld.elf_so` runtime linker, all exercised end to
  end (link → load → interpret → run).
- **The ranlib pair.** `-l` uses a `__.SYMDEF` index when present, and abandons it
  wholesale on one stale offset — half a stale index would pull in arbitrary
  members. That is why [`vax11-ranlib`](../vax11-ranlib/) exists.

## Documentation

- **[User guide](docs/user-guide.md)** — the options, the universe, static vs
  dynamic.
- **[Design](docs/design.md)** — the three jobs, the pc-relative trap, the
  native-format conversion, `-r`, and the ELF static/dynamic path.

## Build and test

    make          # builds ../../bin/vax11-ld
    make check    # links objects/archives/shared libs and RUNS them under apsim:
                  # native format per era, all 26 universes, the ELF + dynamic
                  # path, and the failures that look like successes

The whole linker is `ld.c`; object formats come from `../common/vaxobj.h` and
`a.out.h`, the archive format from `../common/vaxar.h`.
