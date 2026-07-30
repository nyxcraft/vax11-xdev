# vax11-nm — user guide

`vax11-nm` lists the symbols in a VAX object file, or in every member of an
archive — whichever personality built it. It reads the VAX object formats this
toolchain produces and meets (both a.out flavours and ELF), detects which one it
is looking at, and prints one line per symbol in the familiar `nm(1)` style. It
runs on your host.

For how it works inside — the format detection, the symbol reader, the type
letters — see the [design document](design.md).

---

## 1. Synopsis

```
vax11-nm [-agnoprux] file ...
```

Each `file` is a VAX object or an archive of them. With more than one file, each
listing is headed by the file's name.

---

## 2. Output

One symbol per line, in the classic BSD/GNU layout:

```
00000000 T _printf
         U __doprnt
00000008 D _dg
```

- **value** — 8 hex digits (the symbol's address/offset), or **8 blanks** for an
  undefined symbol, which has no value to show;
- **type letter** — what kind of symbol it is (§3), upper case for a global,
  lower for a local;
- **name**.

For an **archive**, each member's symbols are grouped under a header naming the
member, so you can see which object defines what:

```
libc.a(printf.o):
00000000 T _printf
         U __doprnt
```

The archive's own symbol directory (`__.SYMDEF` or `/`) is skipped — it is
`ranlib`'s index, not a member with symbols of its own.

---

## 3. Type letters

Upper case = a **global** (external) symbol, lower case = a **local**.

**a.out objects:**

| letter | meaning |
|---|---|
| `T` / `t` | text (code) |
| `D` / `d` | data |
| `B` / `b` | bss (zero-initialised) |
| `A` / `a` | absolute |
| `C` | common (uninitialised global) |
| `U` | undefined — a reference to be satisfied elsewhere |
| `F` | file-name symbol |
| `?` | a type this `nm` does not recognise |
| `-` | a debugger (STAB) entry — shown only with `-a` |

**ELF objects** add the section-derived and weak distinctions GNU `nm` makes:

| letter | meaning |
|---|---|
| `T` / `t` `D` / `d` `B` / `b` | text / data / bss, from the symbol's section |
| `R` / `r` | read-only data (rodata) |
| `A` / `a` | absolute |
| `C` | common |
| `U` | undefined |
| `W` / `w` | weak (function or untyped) — defined / undefined |
| `V` / `v` | weak **object** (weak data) — defined / undefined |

The output is **byte-identical to the host GNU `nm`** on real VAX ELF files — it
is checked that way in the test suite.

---

## 4. Options

| option | meaning |
|---|---|
| `-a` | also list debugger (STAB) and section/file entries, normally hidden |
| `-g` | only **global** (external) symbols |
| `-u` | only **undefined** symbols |
| `-n` | sort by **value** (numeric), not by name |
| `-p` | do **not** sort — symbol-table order |
| `-r` | **reverse** the sort |
| `-o` | prepend the file (and archive-member) name to every line |
| `-x` | accepted; values are already printed in hex |

The default sort is by name. Flags may be combined and glued to the dash
(`nm -gn`, `nm -ur`).

Two option letters are worth calling out because other `nm` families reuse them
differently: here `-o` means **prepend the name** (as BSD `nm` does), *not* octal
output; and `-x` is accepted as a no-op (SysV `nm` used it to force hex, which is
already the default here). `-n` sorts by **value** (BSD's meaning), not by name.

---

## 5. What it reads

The object format is **detected**, never declared:

- **a.out**, both flavours — the pre-4.0 form (32V, 3BSD, System III) that carries
  each symbol's name *inside* its 16-byte entry, and the 4.0-and-later form whose
  12-byte entries index a separate string table. They look nearly identical on
  disk; `nm` tells them apart from the header and a consistency check, rather than
  guessing (see [design §2](design.md)).
- **ELF32-VAX** — the NetBSD and OpenBSD object world.
- **archives** — every format `vax11-ar` reads (old-vax, bsd-portable,
  bsd-extended, sysv-portable, sysv1); each object member is listed and tagged.

A file that is not a VAX object is reported and skipped, not misread.

---

## 6. Exit status

- **0** — success.
- **1** — a fatal error (unreadable file, out of memory).
- **2** — a usage error (unknown option).

A file that is not an object is a per-file diagnostic, not a fatal error, so a
run over many files continues past a stray one.

---

## 7. Examples

```
vax11-nm printf.o                 # list one object's symbols
vax11-nm -g libc.a                # every member, globals only, member-tagged
vax11-nm -u main.o                # just the unresolved references
vax11-nm -n prog                  # sort by address
vax11-nm -o *.o | grep ' T '      # find which object defines each text symbol
vax11-nm -a dbg.o                 # include the debugger (STAB) entries
```

Continue to the [design document](design.md) for the format detection and the
type-letter internals.
