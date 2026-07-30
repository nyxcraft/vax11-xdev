# vax11-objedit

Change header fields in place, in whichever personality the file is — a.out
(either flavour) or ELF32-VAX. The `elfedit` of this toolchain, and the editing
companion to [`vax11-objread`](../vax11-objread/): that one shows a header, this
one pokes it.

    vax11-objedit [--entry N] [--magic N] [--stamp N]
                  [--machine N] [--type N] [--osabi N] file ...
    vax11-objedit --show file ...

**Everything here is a poke, and a poke that would relocate the file is not one.**
The tool changes only fields that are genuinely one byte in a known place with
nothing computed from them — so a change is exactly that many bytes different and
the file never grows. The edits that *look* like field pokes but are not, it
refuses:

- **`--magic` to or from `0413`** — a 0413 object starts its text at 1024 where
  the others start at 32, so this would move every byte after the header and
  leave a file that still passes every check and disassembles as rubbish. That is
  `vax11-objcopy`'s job (it rewrites). `0407 ↔ 0410` is allowed — the file does
  not move.
- **`--stamp` on a BSD object** — those two bytes are the top half of the magic
  there, not a stamp.
- **a field for the wrong format** (`--machine` on an a.out, `--magic` on an ELF)
  — reported, skipped, and the exit status is nonzero, while applicable edits in
  the same run still apply.

`--show` only reads, so it works on a file you cannot write.

## Documentation

- **[User guide](docs/user-guide.md)** — the options, what each sets, the
  refusals, and examples.
- **[Design](docs/design.md)** — the poke premise, why `0413`/`a_stamp`/cross-
  format edits are refused, byte-exactness, and the readelf read-back testing.

## Build and test

    make          # builds ../../bin/vax11-objedit
    make check    # 13 checks: both a.out flavours, the 0413 and a_stamp
                  # refusals, read-only --show, and ELF edits read back by readelf

Format detection comes from the shared `../common/vaxobj.h`; the edits are direct
byte writes at known header offsets.
