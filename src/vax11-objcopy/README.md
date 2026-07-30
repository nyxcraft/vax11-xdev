# vax11-objcopy

Copy a VAX object, optionally converting it — between the two a.out flavours, from
a.out to ELF32-VAX, or down to a raw binary image — and strip symbols on the way,
for a.out or ELF.

    vax11-objcopy [-O FORMAT] [-S] [-g] [-j SEG] in [out]
      -O a.out-bsd | a.out-sys3 | elf32-vax | binary
      -S  drop the symbol table and relocation (ELF: .symtab + debug)
      -g  drop only the debugger entries (ELF: the debug sections)
      -j text | data     write just that a.out segment, raw

**The writer over the shared object model** ([`vax11-objdump`](../vax11-objdump/)
and [`vax11-objread`](../vax11-objread/) are the readers). Every operation rebuilds
only the parts the target format represents differently and leaves the rest exactly
as it was:

- **between the a.out flavours** — rebuilds the symbol table (12-byte with a string
  table ↔ 16-byte with inline 8-char names) and rewrites the header last, because
  the magic's *width* changes. Toward System III, names truncate to eight
  characters; a collision is reported and makes the exit non-zero — the one loss a
  caller cannot detect afterwards.
- **a.out → ELF32-VAX** (`-O elf32-vax`) — an `ET_REL` object whose relocation
  addends are *converted*, not copied (a.out is REL, ELF/VAX is RELA), checked
  against the host `readelf`.
- **`-S`/`-g`** — the same removals `vax11-strip` makes, so `objcopy -S` on an ELF
  is byte-identical to stripping it (shared `../common/vaxelfstrip.h`).
- **`-O binary`/`-j`** — the raw loadable image: a.out text+data, or an ELF's
  `PT_LOAD` segments.

Conversions and strips preserve the file mode and write atomically (temp + rename).

## Documentation

- **[User guide](docs/user-guide.md)** — the formats, what each option does, and
  examples.
- **[Design](docs/design.md)** — the symbol-table rebuild, the header-width rewrite,
  the RELA addend conversion, the shared ELF remover, and the testing.

## Build and test

    make          # builds ../../bin/vax11-objcopy
    make check    # 14 checks: the bsd->sys3->bsd round trip, the 8-char collision,
                  # a.out->ELF checked vs readelf, and the ELF strip / -O binary

`vax11-objdump` — the reader over the same model — is documented in
[its own directory](../vax11-objdump/).
