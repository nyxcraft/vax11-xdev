# vax11-objread — user guide

`vax11-objread` prints the on-disk structures of a VAX object exactly as they
sit in the file — for both a.out flavours and for ELF32-VAX. Where `vax11-nm`,
`vax11-size`, and `vax11-objdump` report *through* a normalised model,
`objread` shows the raw fields: the bytes of the a.out magic and both ways to
read them, ELF's `e_ident` byte by byte, `sh_link`/`sh_info`, `st_shndx`, the
program headers, the dynamic section. It is the tool you reach for when the
model itself is what you doubt. It runs on your host.

For *why* it is one tool spanning both formats — and how it decides an ambiguous
a.out header — see the [design document](design.md).

---

## 1. Synopsis

```
vax11-objread [-h] [-S] [-s] [-r] [-p] [-d] [-A] [-a] file ...
```

With no option, `-h` (the file header) is assumed. Each `file` may be an object
or an archive of them.

---

## 2. What each option shows

| option | shows |
|---|---|
| `-h` | the **file header** — for a.out, both readings of the magic and the deciding test; for ELF, `e_ident`, `e_type`, `e_machine`, entry, and the table offsets |
| `-S` | **sections** (ELF) with every field — type, flags, addr, offset, size, entsize, link, info, align; for a.out, the header's own **segments** in file order (a.out has no section table) |
| `-s` | the **symbol table** — raw `n_type`/`n_other`/`n_desc` and the `n_strx`→name for a.out; value/size/type/bind/shndx/name for ELF |
| `-r` | **relocation** — address, symbol, pcrel, length, extern, and the spare offset bit (a.out) |
| `-p` | **program headers** (ELF) — type, offsets, addresses, sizes, R/W/X flags, align |
| `-d` | the **dynamic section** (ELF) — the `DT_*` tags by name, with `DT_NEEDED`/`SONAME` resolved to the string they point at |
| `-A` | **archive** member headers — name, size, and offset of each member |
| `-a` | all of the above |

Types and tags are **named**, not numbered — `EXEC`, `VERSYM`, `GNU_EH_FRAME`,
`DT_NEEDED libc.so.12` — because a number you have to look up defeats the point.
An unknown type prints as its hex value, never as `?`.

---

## 3. The a.out ambiguity, shown

A VAX a.out header is 32 bytes and begins `0407`/`0410`/`0413` in both the BSD
and the pre-4.0 (System III) lineages — but the two disagree about what the
bytes *after* the magic mean. `-h` prints **both readings and the test that
decided between them**:

```
  bytes 0-3 07 01 00 00
            as a 4-byte magic: 0407
            as 2-byte magic + a_stamp: 0407, 0x0000
  read as   a.out-bsd
  a_text    12         a_data  4
  ...
  symbols divide by 12: yes
```

When `a_stamp` is zero — as it is in 3BSD's own 1979 objects — the stamp cannot
decide, and the symbol table's divisibility does. A tool that only announced its
answer would give you no way to check it; this one reports the evidence.

---

## 4. ELF: the same fields the host readelf shows

For an ELF file, `objread`'s `-h`/`-S`/`-s`/`-p`/`-d` carry the same fields, with
the same type names, as the host's own GNU `readelf` — it is checked field-for-
field against it in the test suite. The dynamic section resolves `DT_NEEDED` and
`DT_SONAME` to their strings by mapping `DT_STRTAB`'s address back through the
`PT_LOAD` that contains it, so you see `DT_NEEDED libc.so.12`, not an address.

---

## 5. Exit status

- **0** — success.
- **2** — a usage error (unknown option, or no files given).

A file that is not a VAX object is reported (with its first bytes) and the run
continues.

---

## 6. Examples

```
vax11-objread prog                # the file header (default)
vax11-objread -h obj.o            # both magic readings and the format verdict
vax11-objread -S -p prog          # ELF sections and program headers
vax11-objread -d prog             # the dynamic section, DT_NEEDED by name
vax11-objread -s obj.o            # raw symbol fields, not nm's single letter
vax11-objread -a libc.a           # everything, for every archive member
```

Continue to the [design document](design.md) for the raw-vs-normalised split and
the ELF field decoding.
