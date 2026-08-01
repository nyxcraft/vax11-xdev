# vax11-objcopy — design

This document describes how `objcopy` converts between the object formats — the
symbol-table rebuild, the header rewrite, the relocation-addend arithmetic, the
ELF section removal — and how each is checked. For how to *use* it, see the
[user guide](user-guide.md).

The tool is `objcopy.c`, over `../../common/vaxobj.h` (the read model),
`../../common/vaxelfw.h` (the a.out→ELF encoder, shared with `as -melf`), and
`../../common/vaxelfstrip.h` (the ELF section remover, shared with `vax11-strip`).

---

## 1. Convert what differs, keep what does not

Every operation here rebuilds the parts of the file that the target format
represents differently and leaves the rest exactly as it was. That is the whole
of `objcopy`: the interesting work is wherever the two formats disagree.

---

## 2. Between the a.out flavours

BSD and System III a.out disagree about the two things an object is mostly made
of — the header and the symbols:

| | BSD | System III |
|---|---|---|
| header | 4-byte magic | 2-byte magic + `a_stamp` |
| symbol | 12 bytes, name = string-table index | 16 bytes, name inline (8 chars) |

So the conversion rebuilds the symbol table in the other shape — moving each name
between an inline field and a string table, keeping `n_type`/`n_other`/`n_desc`/
value — and **rewrites the header last, because the magic's *width* changes**.
Writing a 4-byte BSD magic over a System III header would clear `a_stamp`; writing
a 2-byte one over a BSD header would leave the old top half in place. Doing the
header last, at the right width, avoids both.

**Toward System III, names truncate to eight characters, and truncation can
collide.** Two symbols differing only after the eighth become one name with two
values, which a later link resolves silently and wrongly — the one loss a caller
cannot detect afterwards. So it is reported per symbol, counted, and made a
non-zero exit. The suite's round trip (`bsd → sys3 → bsd`) must reproduce the
symbol table exactly for names that fit; across 82 real objects whose names all
fit, it does, and text/data and symbol values survive on all 95 tested.

---

## 3. a.out to ELF32-VAX

`-O elf32-vax` hands the decoded a.out to `vaxelfw.h`, which writes an `ET_REL`
object: `.text`, `.data`, `.bss`, a symbol table, and `.rela.text`/`.rela.data`.
Two things need converting rather than copying, both because a.out is a **`REL`**
format (the addend lives in the bytes) and ELF/VAX is **`RELA`** (the addend lives
in the record):

- **the pc-relative addend.** a.out stores `A = −(r_address + size)`, correct for a
  segment loaded at zero; ELF's `R_VAX_PC32` is `S + A − P` where `P` is the
  *address of the field*. Equating them gives `A_elf = A_aout + r_offset` — so a
  copied addend is wrong by the field's own offset in the section, small and
  fatal. It is checked through the host `readelf`, so the arithmetic is not graded
  by the code that produced it.
- **the symbol value.** an a.out symbol's value is an address in the flat a.out
  image (data after text, bss after that); an ELF `st_value` is an offset *within
  its section*, and a COMMON symbol (a.out: `N_UNDF` with a non-zero value = its
  size) becomes `SHN_COMMON` with the size in `st_size`. Both are handled in the
  encoder.

The result is a valid `ET_REL` EM_VAX object with every original symbol name
present — verified on 60 real objects, each accepted by the host `readelf`.

ELF is not converted the other way; `-O` toward a.out on an ELF is refused. This
toolchain builds a.out and reads ELF, and does not synthesise a.out from ELF.

---

## 4. Stripping (shared with vax11-strip)

`-S` (all symbols + relocation) and `-g` (debug only) are the same removals
`vax11-strip` makes. For a.out they are a header poke — zero `a_syms`/`a_trsize`/
`a_drsize` (and, for `-S`, drop the tables); for ELF they remove whole sections
through `vaxelfstrip.h`, so **`objcopy -S` on an ELF is byte-identical to
`vax11-strip`** (one remover, two callers — the suite asserts the byte-identity).

---

## 5. Raw images

`-O binary` and `-j` write bytes with no header. For an a.out that is the text+data
image, or a single segment with `-j text`/`-j data`. For an **ELF** it is the
**loadable image**: each `PT_LOAD` segment placed at its virtual address, from the
lowest such vaddr to the highest `vaddr + filesz`, with the gaps between segments
zero — the ELF analogue of the a.out extract, and the one flag whose ELF case was
missing until this audit. It is validated by confirming the image spans exactly
the `PT_LOAD` range and every segment's bytes land at the right offset.

Every path that produces a full object (a conversion or a strip) writes to a
securely-created temp (`mkstemp` in the target's own directory — no planted name
or symlink is followed) and `rename`s it over the target with the input's mode,
so an in-place operation is atomic and mode-preserving; every write, flush, chmod
and close is checked before the rename. The raw-extract paths write the named
output directly.

---

## 6. Testing

`make check` (14 checks): the full `bsd → sys3 → bsd` round trip reproducing the
symbol table; the text unchanged across a format change (through the
disassembler, so a shift shows as different *code*); the eight-character
collision reported with a non-zero exit; `-S` and `-j`; the a.out→ELF conversion
accepted by `readelf` with the pc-relative addend confirmed to be `offset − 4`;
`-S` on an ELF byte-identical to `vax11-strip` and `-g` keeping the symbol table;
and `-O binary` on an ELF producing an image whose size equals the `PT_LOAD` span.

---

## 7. For a maintainer

- **objcopy is the writer; objdump/objread are the readers.** All three share the
  read model; the encoders (`vaxelfw.h`, `vaxelfstrip.h`) are shared with `as` and
  `strip` so there is one of each.
- **Rewrite the header at the right width, last.** The 4-byte/2-byte magic split
  is the subtle part of an a.out flavour change.
- **Convert addends and symbol values into ELF; never copy them.** Hold the result
  to the host `readelf`.
- **`objcopy -S` on ELF must equal `vax11-strip`** — that byte-identity is the
  contract of the shared remover, and the suite checks it.
