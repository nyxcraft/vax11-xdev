# vax11-objdump — design

This document describes how `objdump` dumps each object format, how the ELF
relocation is decoded (the part no other tool here does), and why the tool has no
disassembler of its own. For how to *use* it, see the [user guide](user-guide.md).

The tool is one file, `objdump.c`, over the shared `../../common/vaxobj.h` model.

---

## 1. The normalised reader

`objdump` is the *friendly* view: it reports **through** `vaxobj.h`, which
flattens the object formats into one model, so its symbol type letters are the
same ones `nm` prints and it names magics, section flags, and relocation types
rather than showing bare numbers. Its sibling `vax11-objread` is the *raw* view —
the same bytes, unflattened, field by field. Both span every personality; they
differ in presentation, not in coverage.

That framing carries one obligation the tool did not originally meet: **it must
dump ELF too.** Every other reader here (`nm`, `size`, `strings`, `objread`)
handles ELF; objdump used to print only the format line and stop, which made it
the one reader that did not span the personalities. So the ELF path was written.

---

## 2. a.out

For an a.out object `-f`/`-h`/`-t`/`-r` read the header fields, the segment sizes,
the symbol table, and the relocation straight from the shared reader:

- the symbol table's **stride** is named — 12 bytes with a string table (BSD) or
  16 with the names inline (System III) — because that stride *is* the difference
  between the flavours;
- `a_stamp` is shown **only** for System III. In a BSD header those two bytes are
  the top half of the 4-byte magic, so printing a stamp there would be reporting a
  field that does not exist — exactly the trap `vaxobj.h` exists to avoid, and the
  suite checks both directions of it;
- **relocation is resolved to symbol names** — a bare ordinal would be correct but
  useless, and the *wrong* name is worse, so the test requires a known external
  reference to come back named.

The values all come through the same `vo_*` reader `nm`/`size`/`objread` use, so a
bug there would show everywhere; the a.out dump was verified correct on 108 real
objects across 32V–V10 (header and segments), with `-t`'s names and letters equal
to `nm`'s and `-r`'s counts equal to the raw headers.

---

## 3. ELF

`elf_dump` mirrors the a.out path in objdump's style:

- **`-f`** — the ELF header, with the file type *named* (`EXEC`/`DYN`/`REL`) and
  `EM_VAX` called out.
- **`-h`** — the sections, each with objdump's flag words derived from `sh_type`
  and `sh_flags`: `CONTENTS` (has file bytes), `ALLOC`, `LOAD`, `RELOC`,
  `READONLY`, `CODE`, `DATA`.
- **`-t`** — the symbol table, read through `vo_nsyms`/`vo_sym_at` with the letter
  from `vo_typechar_elf_sec`, so the letters are exactly `nm`'s.
- **`-r`** — the relocation, which **no other tool here prints**. It walks the
  `SHT_RELA` sections; each 12-byte record is `r_offset`, `r_info` =
  `(symbol << 8) | type`, and `r_addend`. The VAX type is named
  (`R_VAX_GLOB_DAT`, `R_VAX_JMP_SLOT`, `R_VAX_RELATIVE`, `R_VAX_COPY`, …), and the
  symbol is resolved through the **RELA section's own linked symbol table** (its
  `sh_link`) and *that* table's string table — because a dynamic relocation
  points into `.dynsym`/`.dynstr`, not the static `.symtab`. A record with no
  symbol (a `RELATIVE`) simply shows none.

The proof is external: on real VAX ELF binaries the section sizes/addresses match
a ground-truth decode, the symbols equal `nm`, and the relocation offsets and type
names are **identical to the host `readelf`**, with the symbols resolved by name.

---

## 4. No decoder of its own

`-d` disassembles by running `vax11-das`, not by carrying a second decoder.
There is exactly one decoder in this toolchain; a second that drifted from it
would be worse than none, and the moment the two disagreed about what they
*decode* rather than how they *print* it there would be two answers and no way to
notice. `das` grew an `-O` flag that prints in objdump's layout; the suite strips
both listings to their instruction text and requires them identical. `das` is
a.out only, so `-d` on an ELF says so plainly instead of failing raw. objdump
locates `das` beside its own binary (`$VAX11_DAS` overrides, `$PATH` last),
because a disassembly silently missing is worse than one that fails loudly. It
spawns `das` with `fork`/`execlp` and an argument vector — never through a shell
— so a pathname or `$VAX11_DAS` holding quotes or shell metacharacters is passed
through literally and cannot be interpreted as a command.

---

## 5. Testing

`make check` (12 checks) builds an a.out fixture and a System III one and checks:
the magic is named; `a_stamp` is claimed for System III and *not* for BSD; both
strides are reported; an undefined reference comes back named in the relocation;
archives are walked; `-d` produces a disassembly; and the two `das` modes decode
identically. For ELF, when the sets are present: the header/sections/symbols are
dumped (`.text` reads `CODE`, `.dynsym` is present), the **relocation offsets and
types are compared record-for-record to the host `readelf`** and a `JMP_SLOT` is
confirmed resolved to its symbol, and `-d` on an ELF gives the a.out-only note.

---

## 6. For a maintainer

- **objdump is the normalised view; objread is the raw one.** Keep both spanning
  every format; if you add a field, add it here in named/friendly form and in
  objread as a raw field.
- **The symbol path goes through `vo_*`** for both a.out and ELF, so the type
  letters cannot drift from `nm`. Do not decode symbols locally.
- **ELF relocation resolves through the RELA section's own `sh_link`**, not the
  static symtab — a dynamic reloc names a `.dynsym` symbol. Hold `-r` to `readelf`.
- **One decoder.** `-d` delegates to `das`; never add a second decoder to objdump.
