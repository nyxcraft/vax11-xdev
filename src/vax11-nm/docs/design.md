# vax11-nm — design

This document describes how `vax11-nm` lists an object's symbols: how it tells
the VAX object formats apart, the shared reader it pulls symbols through, the
type letter it assigns each one, and how it walks an archive. For how to *use*
it, see the [user guide](user-guide.md).

The tool is one file, `nm.c` (~310 lines). The hard part — reading the two a.out
flavours and ELF, and mapping a symbol to a type letter — lives in
`../../common/vaxobj.h` (the `vo_*` reader that `size`, `strip`, `objdump`,
`lorder`, and `ranlib` share), and the archive walk uses the format model in
`../../common/vaxar.h`. So `nm.c` itself is mostly option handling, sorting, and
formatting.

---

## 1. Two a.out formats that look identical

The awkward fact `nm` exists to handle: a VAX a.out header is 32 bytes and begins
`0407`/`0410`/`0413` in *both* the BSD and the pre-4.0 lineages, but everything
after diverges:

| | BSD (4.0BSD onward, Ultrix, and ELF's ancestor) | pre-4.0 (32V, 3BSD, System III) |
|---|---|---|
| magic | a 4-byte `int`, so bytes 2–3 are **zero** | a 2-byte `short`, then `a_stamp` |
| symbol entry | **12** bytes | **16** bytes |
| the name | an index into a string table | **inside** the entry, 8 bytes |
| string table | after the symbols, length in its first longword | none at all |

Reading one as the other does not *fail* — it walks the symbol table at the wrong
stride and reads names from a string table that is not there, producing plausible
garbage. So `vo_detect()` checks the stamp **and** that the symbol table divides
evenly by the stride and fits inside the file, and refuses when neither reading
is consistent, rather than picking one. ELF is unambiguous (`\x7fELF`).

No System III VAX object survives in the reference trees — that distribution's
libraries are PDP-11 — so the pre-4.0 path is exercised by a hand-built object in
the test suite.

---

## 2. The shared reader

`nm` never decodes a symbol table itself; it goes through `vo_*` (`vaxobj.h`):

```c
vo_detect(d, n, &e);          /* format + header facts, or a refusal */
ns = vo_nsyms(&e);
for (i = 0; i < ns; i++) vo_sym_at(d, n, &e, i, &s);   /* one normalised symbol */
```

`struct vo_sym` is normalised across formats — `name`, `value`, `size`, the raw
`type` byte (or ELF `st_info`), `other`, `desc` — so the caller does not branch on
the format after detection. The inline-name (16-byte) and string-table (12-byte)
a.out layouts and the ELF symbol table all come out the same shape. This is why
the same reader serves six tools.

---

## 3. The type letter

The letter is the one piece of interpretation `nm` most has to get right, and it
too lives in `vaxobj.h` so every tool agrees.

### 3.1 a.out — `vo_typechar`

Upper case for a global (the `N_EXT` bit), lower for a local:

```
N_STAB bits  -> '-'    (a debugger entry; shown only with -a)
N_FN (0x1f)  -> 'F'    (a file-name symbol)
N_ABS  -> a/A   N_TEXT -> t/T   N_DATA -> d/D   N_BSS -> b/B
N_UNDF -> 'C' if it has a value (a common block), else 'U'
other  -> '?'
```

Two traps this encodes deliberately. **`N_FN` must be tested on the whole byte
before the `N_TYPE` (0x1e) mask** — `0x1f & 0x1e == 0x1e`, so a `case N_FN` inside
the type switch is dead code and a file symbol falls through mislabelled. That was
a real 4.2BSD `nm` bug; here `N_FN` is caught first. And **only `N_UNDF` maps to
C/U** — an unrecognised type is `?`, not silently lumped into the undefined path.

### 3.2 ELF — `vo_typechar_elf` and the section refiner

ELF says less in the symbol entry and more in the section it points at, so the
letter is derived in two steps. `vo_typechar_elf` handles what the entry alone
decides — undefined `U`, common `C`, and the weak split: a weak **object**
(`STT_OBJECT`) is `V`/`v`, a weak function or untyped symbol is `W`/`w`, defined
upper and undefined lower, exactly as GNU `nm` distinguishes them. For a defined
non-weak symbol it returns a provisional `t`, and `vo_typechar_elf_sec` refines it
from the **section flags**: `SHT_NOBITS` → `b` (bss), executable → `t` (text),
writable → `d` (data), else allocated read-only → `r` (rodata) — then upper-cases
for a global. The weak and undefined letters are passed through untouched; their
letter already says all there is to say.

The proof that this matches is external: `nm` output is required to be
byte-identical to the host GNU `nm` on real VAX ELF files (§7).

---

## 4. Filtering and sorting

Each symbol is kept or dropped per the flags before it is collected:

- `-a` off (default) hides debugger/STAB entries (a.out) and `SECTION`/`FILE`
  entries (ELF) — the housekeeping a linker cares about but a reader rarely does;
- `-g` drops non-globals; `-u` keeps only undefined (and weak-undefined) symbols;
- a nameless entry is always dropped.

The kept set is then sorted — by name (default) or value (`-n`), reversed by `-r`,
or left in symbol-table order by `-p` — and printed. Whether a symbol prints a
value or eight blanks is decided by whether it is defined (`U` and `w` are not).

---

## 5. Archives

`do_archive` walks the members with the same format logic `vax11-ar` uses (it
recognises `!<arch>`, the old `0177545`, and `<ar>`), and hands each member that
is an object to `do_object`, tagging its symbols with the member name. The
housekeeping members — `__.SYMDEF`, `__.SYMDEF SORTED`, `/`, `//` — are skipped:
they are the `ranlib` index and the long-name table, not objects. (The `<ar>`
directory is delimited by `ar_syms`, an entry **count** — 12 bytes each — the same
reading the rest of the toolchain uses.) Long-name resolution is not needed: `nm`
prints the member name only for orientation, and a truncated one still orients.

---

## 6. One output style, on purpose

`nm` prints the BSD/GNU `value type name` line for **every** universe, rather than
switching to System V `nm`'s columnar COFF table (`Name | Value | Class | Type |
Size | Section`) for the SysV universes. Two reasons: the `vo_*` reader handles
a.out and ELF but not COFF, so the columns SysV `nm` fills from COFF type
information could not be populated; and a single, predictable, GNU-compatible
format is what any consumer (a person, or an `nm | grep` idiom) expects. The
option letters follow the BSD meanings for the same reason — `-o` prepends the
name, `-n` sorts by value — with `-x` accepted as a harmless no-op for the SysV
scripts that pass it.

---

## 7. Testing

`make check` builds its a.out objects — both flavours, including a hand-made
System III one — with `vax11-as`, and its archives with `vax11-ar`, then checks
the letters, the undefined-value blanking, `-g`/`-n`, and that each archive
personality is walked and a symbol found in the right member. The ELF path is
held to the strongest standard available: its output must be **byte-identical to
the host's own GNU `nm`** on a real NetBSD/VAX binary — any difference in value,
letter, or order fails immediately. A second real fixture (`dhcpcd`, which carries
weak data objects) guards the `V`/`v` weak-object distinction specifically.

---

## 8. For a maintainer

- **Reading and the type letter live in `vaxobj.h`** (`vo_detect`/`vo_sym_at`/
  `vo_typechar`/`vo_typechar_elf`), shared with `size`/`strip`/`objdump`/`lorder`/
  `ranlib`. A letter fix there fixes every tool; do not fork it into `nm.c`.
- **`nm.c` is filter + sort + format** over the reader's output. Add a display
  option here; add a format or a letter in `vaxobj.h`.
- **Hold the ELF output to `cmp` against the host `nm`** — that is what catches a
  wrong letter, value, or order, and it is what caught the weak-object `V/v` gap.
- **Keep the output universal** (one GNU/BSD-style line for every universe); the
  SysV columnar format is out of scope while there is no COFF reader.
