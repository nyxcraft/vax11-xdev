# vax11-strip — user guide

`vax11-strip` removes the symbol table (and, for a.out, the relocation) from a
VAX object, in place — the way `strip(1)` has since 3BSD. It reads the VAX object
formats this toolchain produces and meets, detects which one it is looking at,
and edits it: rewriting the header for a.out, or removing whole sections for ELF.
It runs on your host.

For how it works inside — the a.out header rewrite, the ELF section removal — see
the [design document](design.md).

---

## 1. Synopsis

```
vax11-strip [-d] [-x] file ...
```

Each `file` is edited in place. Its mode is preserved; an already-stripped file
is left untouched (its mtime included).

---

## 2. What it removes

The default removes **everything a linker or debugger added and a finished
program does not need to run**:

- for **a.out** — the symbol table, the string table, and the relocation;
- for **ELF** — the static symbol table (`.symtab`/`.strtab`) and any debug
  sections. The loaded image is untouched: allocated sections, including the
  dynamic `.dynsym`/`.dynstr` and the `.rela.*` a shared object needs at
  run time, all stay.

A stripped object is smaller and no longer relinkable — which is what strip
means. It still runs.

---

## 3. Options

| option | meaning |
|---|---|
| *(none)* | full strip — remove all symbols (and, for a.out, relocation) |
| `-d` | remove only the **debug** information, keep the symbol table |
| `-x` | keep the **global** symbols, drop the locals — **a.out only** |

- `-d` on a.out drops the debugger (STAB) entries and keeps the rest; on ELF it
  removes the debug sections (`.stab`, `.debug*`) and keeps `.symtab`.
- `-x` keeps the externals and discards the locals. It rewrites the a.out symbol
  table (and, for the BSD flavour, the string table) to do so. On ELF, where this
  would mean rebuilding `.symtab`, it is **not supported**: `vax11-strip` says so
  and leaves the file unchanged — use the plain strip, or `-d`.

---

## 4. What it reads

The object format is **detected**, never declared:

- **a.out**, both flavours — the pre-4.0 form (32V, 3BSD, System III) with 16-byte
  inline-name symbol entries, and the 4.0-and-later form with 12-byte entries and
  a string table. The full strip is *format-agnostic* — it zeroes the header's
  `a_syms`/`a_trsize`/`a_drsize` and truncates at the end of text+data, so it
  never has to read an `nlist` (see [design §1](design.md)). A `0413` object keeps
  its 1024-byte text offset.
- **ELF32-VAX** — a linked executable or shared object (the NetBSD/OpenBSD
  universes). Sections are removed and the section header table rebuilt; the
  program headers, and everything they load, are left exactly where they were.
  Editing an ELF is the same code `vax11-objcopy -S` uses.

A file that is not a VAX object is reported and skipped.

---

## 5. Exit status

- **0** — success (including a file that was already stripped).
- **1** — a fatal error (unreadable/unwritable file, out of memory).
- **2** — a usage error (unknown option, or no files given).

---

## 6. Examples

```
vax11-strip prog                  # full strip: symbols and relocation gone
vax11-strip -d prog               # keep the symbol table, drop debug info
vax11-strip -x lib_member.o       # keep the globals, drop the locals (a.out)
vax11-strip *.o                   # strip many files in place
```

The companion `vax11-objcopy` performs the same removal under `-S` (full) and
`-g` (debug only), and additionally converts between the object formats.

Continue to the [design document](design.md) for the header rewrite and the ELF
section surgery.
