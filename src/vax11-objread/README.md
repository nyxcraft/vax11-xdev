# vax11-objread

The structures on the disk, as they actually are — for both a.out flavours and
for ELF32-VAX.

    vax11-objread [-h] [-S] [-s] [-r] [-p] [-d] [-A] [-a] file ...
      -h header   -S sections/segments   -s symbols   -r relocation
      -p program headers (ELF)   -d dynamic (ELF)   -A archive   -a all

**Raw against normalised, not ELF against a.out.** Every other reader here reports
*through* the normalised `../common/vaxobj.h` model, which flattens the two a.out
flavours (and ELF) into one shape so the tools need not care which they hold —
the right default, and exactly what you cannot use when the model itself is what
you doubt. `objread` shows the fields where they sit: both readings of an
ambiguous a.out magic and the test that decided between them; ELF's `e_ident`
byte by byte, `sh_link`/`sh_info`, `st_shndx`, the program headers, the dynamic
section. Types are named — `EXEC`, `VERSYM`, `GNU_EH_FRAME`, `DT_NEEDED
libc.so.12` — and on ELF the output matches the host `readelf` field-for-field.

It is one tool across both formats on purpose: GNU split `readelf` from `objdump`
only because BFD's ELF support was once weak, and splitting by *format* is the one
place this project would contradict its rule that every tool spans the
personalities behind one name. LLVM made the same call with `llvm-readobj` — which
is what the rename from `readobj` to `objread` records.

## Documentation

- **[User guide](docs/user-guide.md)** — what each option shows, the a.out
  ambiguity made visible, and examples.
- **[Design](docs/design.md)** — the raw-vs-normalised split, the format-deciding
  test, the complete ELF field decoding, the dynamic-section address mapping, and
  the readelf cross-check.

## Build and test

    make          # builds ../../bin/vax11-objread
    make check    # 15 checks: the a.out magic ambiguity and its verdict, both
                  # flavours, and ELF cross-checked field-for-field vs readelf

Format detection and the table locations come from the shared `../common/vaxobj.h`;
`objread.c` then reads and names the raw fields itself.
