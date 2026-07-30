# vax11-objcopy — user guide

`vax11-objcopy` copies a VAX object, optionally converting it: between the two
a.out flavours, from a.out to ELF32-VAX, or down to a raw binary image — and it
can strip symbols on the way through, for a.out or ELF. It is the *writer* over
the shared object model; `vax11-objdump`/`vax11-objread` are the readers. It runs
on your host.

For how each conversion works — the symbol-table rebuild, the relocation-addend
arithmetic, the ELF section removal — see the [design document](design.md).

---

## 1. Synopsis

```
vax11-objcopy [-O FORMAT] [-S] [-g] [-j SEG] in [out]
```

`out` defaults to `in` (edit in place). `FORMAT` is one of `a.out-bsd`,
`a.out-sys3`, `elf32-vax`, or `binary`.

---

## 2. What it does

| option | effect |
|---|---|
| `-O a.out-bsd` / `-O a.out-sys3` | convert between the two a.out flavours |
| `-O elf32-vax` | convert an a.out to an `ET_REL` ELF32-VAX object |
| `-O binary` | write the raw **loadable image** (a.out: text+data; ELF: the PT_LOAD segments) |
| `-j text` / `-j data` | write just that a.out segment, raw |
| `-S` | drop the symbol table and relocation (ELF: `.symtab` + debug sections) |
| `-g` | drop only the debugger entries (ELF: the debug sections) |

The input's format is detected; the output format is what you ask for (or the
same, for a plain copy or a strip).

---

## 3. Converting between the a.out flavours

The two flavours disagree about the two things an object is mostly made of:

| | BSD | System III |
|---|---|---|
| header | 4-byte magic | 2-byte magic + `a_stamp` |
| symbol | 12 bytes, name is a string-table index | 16 bytes, name **inline**, 8 chars |

So the conversion rebuilds the symbol table in the other shape and rewrites the
header last. **Converting toward System III truncates names to eight characters,
and truncation can collide** — two symbols differing only after the eighth become
one name with two values, which a later link resolves silently and wrongly. That
is reported per symbol and **makes the exit status non-zero**; it is the one thing
about the conversion a caller cannot discover afterwards.

## 4. Converting a.out to ELF32-VAX

`-O elf32-vax` writes an `ET_REL` object with `.text`/`.data`/`.bss`, a symbol
table, and `.rela` sections. The relocation **addends are converted, not copied**:
a.out is `REL` (the addend is in the bytes) and ELF/VAX is `RELA` (the addend is
in the record), and for a pc-relative reference the two differ by the field's own
offset. Getting this wrong is small, plausible, and fatal — so it is checked
against the host's `readelf`.

ELF input is not converted back to a.out (this toolchain builds a.out and reads
ELF; it does not synthesise a.out from ELF); `-O` toward a.out on an ELF is
refused with a clear message.

---

## 5. Stripping, and raw images

- **`-S`** removes the symbol table and relocation; **`-g`** removes only the
  debug information. On ELF these remove whole sections — the same code
  `vax11-strip` uses, so `objcopy -S` on an ELF is byte-identical to stripping it.
- **`-O binary`** / **`-j`** write raw bytes with no header: for an a.out, the
  text+data image (or one segment with `-j`); for an ELF, the loadable image built
  from its `PT_LOAD` segments.

A conversion or strip preserves the file's mode and writes atomically (a temp
file renamed over the target), so an in-place operation cannot leave a
half-written object.

---

## 6. Exit status

- **0** — success.
- **1** — an error, or a name-truncation collision converting to System III.
- **2** — a usage error.

---

## 7. Examples

```
vax11-objcopy -O a.out-sys3 bsd.o sys3.o    # BSD -> System III
vax11-objcopy -O elf32-vax obj.o obj.elf    # a.out -> ELF32-VAX
vax11-objcopy -S prog                        # strip in place (a.out or ELF)
vax11-objcopy -O binary prog rom.bin         # the raw loadable image
vax11-objcopy -j text obj.o text.bin         # just the text segment
```

Continue to the [design document](design.md) for the symbol-table rebuild and the
relocation-addend conversion.
