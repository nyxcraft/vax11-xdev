# vax11-objdump

Show what is inside a VAX object — the header, the segments or sections, the
symbol table, and the relocation — for both a.out flavours and ELF32-VAX, and for
every member of an archive.

    vax11-objdump [-a] [-f] [-h] [-t] [-r] [-d] [-x] file ...
      -f header   -h segments/sections   -t symbols   -r relocation
      -a archive members   -d disassemble (a.out)   -x all of the above

**The normalised, friendly reader.** It reports *through* the shared
`../common/vaxobj.h` model, so its symbol type letters agree with
[`vax11-nm`](../vax11-nm/) and it *names* things — `0410 (NMAGIC)`, `.text …
CODE`, `R_VAX_JMP_SLOT setvbuf` — rather than printing bare numbers. The raw,
field-by-field view is [`vax11-objread`](../vax11-objread/)'s; this is the
readable one. Both span every personality.

- **a.out**, both flavours — reports the symbol *stride* (12 with a string table,
  16 with inline names) because that is the difference, and shows `a_stamp` only
  for System III (in a BSD header those bytes are the top half of the magic).
- **ELF32-VAX** — the header, the sections with objdump's flag words, the symbol
  table, and the **relocation** — which no other tool here prints. On real
  binaries the sections, symbols, and relocation match the host `readelf`.
- **`-d`** disassembles by running [`vax11-das`](../vax11-das/), not a second
  decoder of its own; that decoder is a.out only, so `-d` on an ELF says so.

## Documentation

- **[User guide](docs/user-guide.md)** — what each option shows, a.out and ELF,
  and examples.
- **[Design](docs/design.md)** — the normalised-vs-raw split, the ELF relocation
  decode, the single-decoder rule, and the readelf cross-check.

## Build and test

    make          # builds ../../bin/vax11-objdump
    make check    # 12 checks: both a.out flavours, the a_stamp trap, the das
                  # single-decoder equivalence, and ELF cross-checked vs readelf

`vax11-objcopy` — the writer over the same model — is documented in
[its own directory](../vax11-objcopy/).
