# vax11-objdump / vax11-objcopy

Two more tools over the same object model as [`vax11-nm`](../vax11-nm/) and
[`vax11-strip`](../vax11-strip/), sharing `src/common/vaxobj.h`.

    vax11-objdump [-a] [-f] [-h] [-t] [-r] [-x] file ...
    vax11-objcopy [-O a.out-bsd|a.out-sys3|binary] [-S] [-g] [-j text|data] in [out]

## objdump

Shows the exec header, the segments, the symbol table and the relocation, for
either a.out personality and for every member of an archive.

It reports the things that *differ* rather than flattening them: the symbol
table's stride (12 bytes with a string table, or 16 with the names inline), and
`a_stamp` — but only for System III. BSD's magic is four bytes wide, so those
two bytes are the top half of it; printing a stamp there would be reporting a
field that does not exist, which is exactly the trap `vaxobj.h` was written to
avoid. The test suite checks both directions of that.

Relocation is resolved to symbol names. A relocation printed as a bare ordinal
would be correct but useless; one resolved to the *wrong* name is worse, so the
test requires a known external reference to come back by name.

`-d` disassembles — by running [`vax11-das`](../vax11-das/), not by carrying a
second decoder. `das` grew a `-O` flag that prints in objdump's layout:
addresses colon-tabbed, hex bytes space-separated, labels as
`<addr> <name>:`. Only the *presentation* changes; the moment the two modes
differed in what they **decode** rather than how they print it, there would be
two answers and no way to notice. The test suite strips both listings down to
their instruction text and requires them to be identical.

`objdump` finds `das` beside its own binary, which is the build-tree case;
`$VAX11_DAS` overrides, and `$PATH` is the last resort. It is located rather
than assumed, because a disassembly silently missing is worse than one that
fails loudly.

## objcopy

The interesting operation is `-O` between the two flavours, because they
disagree about the two things an object is mostly made of:

| | BSD | System III |
|---|---|---|
| header | 4-byte magic | 2-byte magic + `a_stamp` |
| symbol | 12 bytes, name is a string-table index | 16 bytes, name **inline**, 8 chars |

So the conversion rebuilds the symbol table in the other shape and rewrites the
header last — because the magic's *width* changes, and writing a 4-byte magic
over a System III header would clear `a_stamp` while a 2-byte one over a BSD
header would leave the old top half in place.

### a.out to ELF32-VAX

`-O elf32-vax` writes an `ET_REL` object: `.text`, `.data`, `.bss`, a symbol
table, and `.rela` sections for the relocation.

**The addends need converting, not copying.** a.out is a `REL` format — the
addend lives in the bytes — and ELF/VAX is `RELA`, with the addend in the
record. For an absolute reference that is a straight move. For a pc-relative
one it is not:

| | rule |
|---|---|
| a.out | the assembler stored `A = −(r_address + size)`; the linker computes `S + A − base` |
| ELF | `R_VAX_PC32` is `S + A − P`, where `P` is the **address of the field** |

Equating them gives **`A_elf = A_aout + r_offset`**. Copying the addend across
unchanged leaves every pc-relative reference wrong by its own offset in the
section — small, plausible, and fatal.

The test checks that through the **host's** `readelf`, so the arithmetic is not
marked by the code that produced it: a `pushab` at offset 6 must come back as
`R_VAX_PC32 ... − 4`.

**Converting toward System III truncates names to eight characters, and
truncation can collide.** Two symbols differing only after the eighth become
one name with two values, which a later link resolves silently and wrongly.
That is reported per symbol and counted, and a collision makes the exit status
non-zero — it is the one thing about this conversion a caller cannot discover
afterwards.

Relocation survives a format change unaltered, since both flavours lay it out
identically; it does not survive `-S`, which is what makes a stripped object
unlinkable.

    make check

Eleven checks across the two, including a full `bsd -> sys3 -> bsd` round trip
that must reproduce the symbol table exactly, and a disassembly comparison that
requires every instruction to be unchanged by the conversion.
