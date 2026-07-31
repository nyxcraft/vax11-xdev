# vax11-das

The VAX-11 disassembler — the **inverse of `vax11-as`**. It reads a VAX a.out
object, linked executable, archive, or ELF32-VAX and prints the instructions
back.

    vax11-das [-a] [-p] [-O] file

It decodes through the **same** instruction tables the assembler encodes from
(`../common/vaxisa.h`), so the two agree by construction on the whole ISA —
G/H floating and the vector unit included — and the `-a` output round-trips:
**`as → das -a → as` reproduces the object byte for byte.**

- **Three input shapes.** A bare object is one listing; a linked `a.out` is split
  back into per-object listings by the `N_FN` file symbols `ld` leaves behind; an
  archive disassembles each member. A single listing goes to stdout, several go
  to `<stem>.<object>.dis` files (or all to stdout with `-p`).
- **Every era's object format.** das reads both symbol-table shapes — the pre-4.0
  (32V/System III/3BSD) 16-byte **inline-name** nlist and the 4.0BSD+
  **string-table** nlist — so it disassembles the native output of every universe
  `vax11-ld` now targets, including NetBSD/OpenBSD's **`MID_VAX`-tagged** a.out
  (a big-endian midmag first word, the header mapped as the head of the text
  segment at `0x1000`), which it decodes and normalises to its 0-based model like
  a system-space kernel. (Both archive formats too: modern `!<arch>` and the
  pre-4.0 `0177545` binary form.)
- **The fix this pass made.** das told the two symbol formats apart by asking
  "does the file end right after the symtab" — true for a bare object, false for
  every archive member but the last, so a non-last 32V/3BSD member's inline symtab
  was misread as the string-table form (garbage names, wrong text boundary). The
  bound is the **object's** end, not the file's; `readsyms` now takes it, and an
  archive of pre-4.0 objects disassembles correctly.
- **ELF32-VAX too.** das reads the `vax11-as -melf` output and `vax11-ld`'s ELF
  (NetBSD/OpenBSD) through an ELF front end that fills the same globals — the
  decoder is unchanged. A relocatable object is fully symbolised (external and
  section RELA relocs both resolve); a linked, stripped image (PT_LOAD, no
  sections) is disassembled past its ELF-header preamble (so code before the
  entry is kept, not just from the entry on).

## Documentation

- **[User guide](docs/user-guide.md)** — the options and what it reads.
- **[Design](docs/design.md)** — the three input shapes, the two era symbol
  formats and the object-end bound, the round-trip guarantee, and the ELF edge.

## Build and test

    make          # builds ../../bin/vax11-das
    make check    # 9 checks: the as->das->as roundtrip, symbol/instruction
                  # decode, the pre-4.0 inline symtab (bare and archived),
                  # disassembling ld's native output across 32v..bsd43,
                  # ELF32-VAX (relocatable, linked/stripped, and a segment gap),
                  # and the NetBSD/OpenBSD MID_VAX-tagged a.out

The whole tool is `das.c`; the instruction set is the shared
`../common/vaxisa.h`, and the on-disk layout `../common/a.out.h`.
