# vax11-objread — design

This document explains why `objread` exists next to `objdump`, how it resolves
the one genuinely ambiguous thing about a VAX a.out header, and how it decodes
ELF field-for-field. For how to *use* it, see the [user guide](user-guide.md).

The tool is one file, `objread.c`. It uses `../../common/vaxobj.h` to detect the
format and locate the tables, but — unlike every other tool — it then reads the
raw bytes directly, because the raw bytes are the point.

---

## 1. Raw against normalised, not ELF against a.out

Every other reader in this toolchain reports *through* `vaxobj.h`, which
deliberately flattens the two a.out flavours (and ELF) into one normalised model
so `nm`, `size`, `strings`, and `objdump` need not care which format they hold.
That is the right default — and it is exactly what you cannot use when the model
itself is what you doubt. `objread` is the reader that shows the fields where they
sit, with the values they hold: the first four bytes of an a.out header rather
than "the magic", both readings when they are ambiguous, ELF's `e_ident` byte by
byte, `sh_link` and `sh_info`, `st_other` and `st_shndx`.

**It is one tool across both formats on purpose.** GNU split `readelf` from
`objdump` because BFD's ELF support was historically weak; that reason does not
apply here, and splitting by *format* would be the one place this project
contradicted its own rule that every tool spans the personalities behind one
name. LLVM reached the same conclusion with `llvm-readobj`. The rename from
`readobj` to `objread` marks exactly this: it is not a readelf that only does
ELF, it is the object reader that does all of them.

---

## 2. The a.out header, and the test that resolves it

A VAX a.out header is 32 bytes and begins `0407`/`0410`/`0413` in both lineages,
but the pre-4.0 form spends bytes 2..3 on `a_stamp` where BSD's magic is four
bytes wide. So `-h` prints **both readings** — the four bytes as one 32-bit magic,
and as a 16-bit magic followed by `a_stamp` — then the format it read, then the
**consistency test that decided it**: the symbol table's size must divide by the
entry stride (12 bytes for BSD, 16 for System III). When `a_stamp` is zero the
stamp cannot decide, and the divisibility does; printing the verdict (`symbols
divide by 12: yes`, or `NO -- the format guess is wrong`) is what lets a reader
check the conclusion rather than take it on faith. This is the tool's whole
reason to exist, and its first two tests assert exactly it.

The rest of the a.out dump is deliberately raw: the symbol table shows
`n_type`/`n_other`/`n_desc` as stored and the `n_strx` index beside the name it
resolves to (`nm` collapses all of that to one letter); the relocation shows
address/symbol/pcrel/length/extern and the spare bit System III repurposes as
`r_offset`. The symbol and relocation *values* come through the shared `vo_*`
reader — the same one the other tools use, so a bug there would show everywhere —
but the framing is the unflattened one.

---

## 3. ELF: name everything, show every field

For ELF the job is to reproduce what the on-disk structures say, named the way
the host `readelf` names them, and the audit found the tool was *correct wherever
it printed a value* but *incomplete* — which for this tool is a bug, since its
purpose is completeness. So the decoding was finished:

- **Type tables are complete and named.** `shtype()` covers the base types plus
  the GNU versioning sections every dynamic VAX/NetBSD binary carries — `VERSYM`
  (`0x6fffffff`), `VERNEED` (`0x6ffffffe`), `VERDEF` — and `INIT_ARRAY`/
  `GROUP`/… ; `ptype()` names the segment types including `GNU_EH_FRAME`
  (`0x6474e550`) and NetBSD's `PAX_FLAGS`; `etype()` names the file type. An
  unknown type prints its **hex value**, never `?` — showing the number is the
  whole point.
- **Every field is shown.** Sections carry `sh_flags` (the `A`/`W`/`X`/`M`/`S`
  letters), `sh_entsize`, and `sh_addralign`, not just addr/offset/size/link/info;
  program headers carry `p_flags` as `R`/`W`/`X`, `p_paddr`, and `p_align`. These
  are exactly the fields the normalised view is entitled to hide and this tool is
  obliged to show.

The proof is external: on real VAX ELF binaries the `-S` and `-p` output matches
the host `readelf` field-for-field and name-for-name.

### The dynamic section

`-d` finds `.dynamic` through the **section table** when there is one and through
**`PT_DYNAMIC`** when there is not — a stripped shared library keeps its program
headers and loses its section headers, and the loader only ever reads the former.
`DT_NEEDED` and `DT_SONAME` name a string by an **address**, so reading it means
mapping that address back through the `PT_LOAD` segment that contains it
(`offset + (addr - p_vaddr)`); assuming offset equals address works on many files
and silently prints rubbish on the rest. The `DT_*` tags are named, including the
OS-specific range (`VERSYM`, `RELACOUNT`, `FLAGS_1`, …) a VAX/NetBSD libc carries.

---

## 4. Archives

An `ar` archive is walked member by member; `-A` prints each member's header
(name, size, offset) and every object member is then dumped in full. The symbol
directory (`__.SYMDEF`, `/`, `//`) is skipped — it is `ranlib`'s index, not an
object.

---

## 5. Testing

`make check` (15 checks) builds an a.out fixture and asserts the two things that
are the point — both magic readings printed, and the deciding divisibility test
reported with them — then converts it to System III with `vax11-objcopy` to prove
the other flavour reads from bytes that look the same, and checks the raw symbol
and relocation fields. The ELF path is held to the host `readelf`: the dynamic
tag names must match it exactly (including the OS-specific ones), `DT_NEEDED` must
resolve to `libc.so.12`, the GNU version section types must be *named* (not `?`),
`-S` must print the flags, `-p` must name the segment types and show R/W/X, and
the full section-type set must equal readelf's.

Beyond the suite, the audit cross-checked 34 NetBSD/VAX binaries — every section
and program-header field identical to a ground-truth decode — and 108 real a.out
objects across 32V–V10, on each of which the header fields and the format verdict
were correct and the symbol names matched `nm`.

---

## 6. For a maintainer

- **This tool reads raw bytes on purpose.** It uses `vaxobj.h` to *find* the
  tables and to decode symbol/relocation *values* (shared, so consistent), but it
  prints the structural fields itself. Don't route it back through the normalised
  view — the unflattened view is the product.
- **Name types, fall back to hex, never `?`.** When a new section/segment/tag type
  turns up, add it to the relevant table; an unrecognised one must still print its
  number.
- **Hold ELF output to `readelf`** — the type names and field values are checked
  against it, and that is what caught the `?`, the missing flags, and the raw
  `p_type` number.
- **a.out has no host oracle** (readelf cannot read it); validate a.out changes by
  the header cross-check, the format verdict, and `nm` agreement on names.
