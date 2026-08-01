# vax11-strip — design

This document describes how `vax11-strip` removes symbols from each object
format: the a.out header rewrite (which never reads a symbol), the string-table
rebuild that `-x` needs, and the ELF section surgery shared with `vax11-objcopy`.
For how to *use* it, see the [user guide](user-guide.md).

`strip.c` handles a.out; the ELF work lives in `../../common/vaxelfstrip.h` so
that `strip` and `objcopy` cannot disagree about it. Format detection and the
header fields come from `../../common/vaxobj.h`.

---

## 1. a.out: stripping is a header poke, not a truncation

An a.out object's `a_syms`, `a_trsize`, and `a_drsize` are *header* fields, and
everything after the text+data image is located through them. The classic
`strip` — 32V through 4.3-Reno — exploited this: to strip, **zero those three
fields and truncate at the end of text+data.** Nothing after the image is copied,
so the symbol table, the string table, and the relocation all fall off together.

The important consequence: the **full strip never reads a symbol**, so it is
*format-agnostic*. The pre-4.0 (16-byte inline-name) and 4.0-onward (12-byte +
string table) flavours differ only in a part of the file the full strip discards
wholesale, so one code path strips both correctly. The only header subtlety is
the magic width — System III spends bytes 2..3 on `a_stamp` where BSD's magic is
four bytes wide — but the full strip only rewrites `a_syms`/`a_trsize`/`a_drsize`,
which sit at the same offsets in both, so even that does not matter here.

A `0413` (demand-paged) object keeps its 1024-byte text offset: that is a
load-time promise about page alignment, not a consequence of what follows the
header.

An object whose three fields are already zero is left completely alone — the file
is not even rewritten, so its mtime is preserved. This matches the
Reno/Net2/4.4 "already stripped is a silent no-op" behaviour.

---

## 2. a.out partial strips: -x and -d rebuild the table

`-x` (keep globals) and `-d` (keep the symbol table, drop debug) cannot truncate —
they keep *some* symbols, so the table is walked and rebuilt through the shared
`vo_*` reader:

- **`-d`** drops the debugger (STAB) entries and keeps the rest.
- **`-x`** keeps the externals (`N_EXT`), including the undefined ones a later
  link still needs, and drops the locals.

For the **BSD** flavour this also **rebuilds the string table**: each surviving
entry's `n_strx` is renumbered into a fresh table (offset 0 kept unused, so a
`strx` of 0 still means "no name"). An entry left pointing into the *old* table
would usually land on a valid string — just the wrong one — which is why the test
suite checks the names that come back, not merely that names come back. For the
**System III** flavour there is nothing to renumber: the name travels inside the
16-byte entry.

The header's `a_syms` is rewritten to the kept size, and `a_trsize`/`a_drsize` are
zeroed (a partially-stripped object is still not relinkable). The file is written
to a securely-created temp (`mkstemp` in the original's own directory, so no
attacker-planted name or symlink is followed) and `rename`d over the original
with its mode preserved; every write, flush, chmod and close is checked, so a
short write is never renamed over the input as a success.

---

## 3. ELF: remove whole sections, move nothing loaded

An ELF has no `a_syms` to poke; symbols live in the `.symtab`/`.strtab`
*sections*, and debug info in its own sections. So `ves_strip` (in
`vaxelfstrip.h`) removes whole sections and rebuilds the section header table
around the gap. Its governing rule is **never move anything loaded**:

1. **Decide what to drop.** Never the null entry, never the section-name table,
   and **never an allocated section**. With the "symbols" choice: the static
   `.symtab`, the `.strtab` it links to, and `.symtab_shndx`; plus any
   *non-allocated* `.rela`/`.rel` whose symbol table is being removed, so a
   stripped relocatable object is left consistent rather than dangling. With the
   "debug" choice: `.stab`, `.stabstr`, `.debug*`. Because the dynamic
   `.dynsym`/`.dynstr` and the `.rela.dyn`/`.rela.plt` a shared object needs at
   run time are *allocated*, they are never eligible — the loaded image is
   preserved intact.

2. **Find the cut** — the lowest file offset of any dropped section that occupies
   file space. Everything below it (the ELF header, the program headers, every
   loaded section) is copied **byte-for-byte**; only kept sections at or past the
   cut are repacked, in file-offset order. A layout in which a kept *allocated*
   section sits past the cut is refused rather than repacked — standard ELF never
   produces one, and moving loadable bytes would invalidate a segment.

3. **Rebuild the section header table**, fixing each kept section's file offset,
   remapping `sh_link` (always a section index) and `sh_info` (a section index
   only for `.rel`/`.rela`) through the old→new index map, and patching the ELF
   header's `e_shoff`, `e_shnum`, and `e_shstrndx`.

Because nothing below the cut moves, the program headers stay correct without
being touched — which is why a stripped shared object still loads and runs.

`strip` maps its modes onto this: the default drops symbols **and** debug (like
GNU `--strip-all`), `-d` drops debug only. `-x` — keep the globals — would mean
rebuilding `.symtab` with a subset of its entries, which the section-removal model
does not do, so on ELF it is refused rather than approximated.

### Shared with objcopy

`vax11-objcopy -S` and `-g` call the same `ves_strip` with the same choices, so
`objcopy -S` on an ELF is **byte-identical** to `vax11-strip` — the suite checks
exactly that. One remover, two callers, for the same reason `vaxelfw.h` holds the
one a.out→ELF encoder: the moment two exist they can disagree, and the wrong one
is whichever nobody tested that day.

---

## 4. Following `strip(1)`

The behaviours are settled by matching the reference `strip`, confirmed against
the vendor sources:

- **Default = full strip**, the common case in every a.out `strip` from V7
  through Reno (which took no options at all).
- **`-d` (debug only)** is the one option the BSD a.out `strip` ever grew, and
  late — Net/2, 1991. **`-x` (keep globals)** is a System V/COFF and GNU flag, not
  a BSD one; this tool provides it for a.out because it is useful and universal.
- **Mode preserved, mtime not** — classic `strip` preserved permissions and reset
  or updated the mtime (only GNU's `-p` preserves dates); an **already-stripped
  file is a no-op**, as in Reno/Net2/4.4.
- **Archives are not descended into.** The BSD a.out `strip` never handled `ar`
  libraries (System III and System V did, partially); strip a member you have
  extracted, or use `vax11-ar`/`vax11-ranlib` around it.

For ELF the reference is GNU `strip`: `--strip-all` (default) drops the symbol
table and debug; `-g`/`-S`/`-d` drop debug only — the mapping used here.

---

## 5. Testing

`make check` builds an a.out fixture with a global, a local, and a data symbol,
so the header rewrite, the value survival, and the `-x` string-table renumber are
each checked; it converts the object to the System III layout with
`vax11-objcopy` to prove the inline-name path; it decodes the stripped header
independently to require `a_syms`/`a_trsize`/`a_drsize` zero *and* the file exactly
text+data long; and it compares the text through the disassembler so a shifted or
truncated image shows as different *code*, not a different byte count.

The ELF path is validated where a byte-for-byte oracle is impossible — the host
binutils cannot process elf32-vax — by other means: a self-contained conversion
(a.out → ELF via `objcopy` → strip) that the host `readelf` must still accept with
no warnings and `nm` must find empty; and, when the NetBSD sets are present, a
real linked binary that is stripped and then **run under apsim**, its output
compared to the original. Beyond the suite, the audit stripped 274 real a.out
objects across 32V–V10 (header consistent, size exact, text/data preserved,
idempotent) and 38 NetBSD/VAX ELF binaries (readelf-clean, `nm`-empty, smaller,
every kept section byte-identical, every allocated offset unchanged, idempotent).

---

## 6. For a maintainer

- **a.out full strip is a header poke + truncate** in `strip.c`; it must stay
  format-agnostic (never read an `nlist`). The `-x`/`-d` rebuild is the only a.out
  code that walks the symbols.
- **ELF removal is `vaxelfstrip.h`**, shared with `objcopy`. Its invariant is
  *never move a loaded byte*: only non-allocated sections are dropped or repacked,
  so the program headers need no adjustment. Keep that invariant, and keep the
  `objcopy -S == strip` byte-identity the suite asserts.
- **`sh_link` is always an index; `sh_info` is one only for `.rel`/`.rela`** —
  remap accordingly, and update `e_shstrndx`. Getting this wrong shows up as a
  `readelf` warning, which the ELF tests treat as failure.
- **No host oracle for elf32-vax:** validate ELF changes with `readelf`, `nm`, and
  an apsim run, not against the host `strip`.
