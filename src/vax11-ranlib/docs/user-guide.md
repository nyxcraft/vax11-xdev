# vax11-ranlib — user guide

`vax11-ranlib` builds an archive's **symbol directory** — the table of contents
that lets `vax11-ld` find which member of a `.a` library defines a given symbol
without opening every member. It is the companion of
[`vax11-ar`](../../vax11-ar/), which deliberately does *not* build one: on the
BSD lineage that has always been `ranlib`'s job, and this tool keeps to that
division. It runs on your host and rewrites a library of VAX objects in place.

For how it works inside — the directory layouts, the object reader, the rewrite
— see the [design document](design.md).

---

## 1. Synopsis

```
vax11-ranlib [-v] archive ...      build (or rebuild) each archive's symbol directory
vax11-ranlib -t  archive ...       report what would be indexed; write nothing
```

Point it at one or more `.a` files. It reads each, extracts the exported symbols
from its object members, and rewrites the archive with an up-to-date directory in
**whichever format the archive already is** — you never tell it which. Running it
again is a no-op, not an accumulation: an existing directory is replaced.

---

## 2. What it does, and when you need it

A library links faster with a symbol directory, and some linkers require one.
`vax11-ranlib` produces the right kind for the archive's format:

| archive format | directory it builds |
|---|---|
| `bsd-portable`, `bsd-extended`, `old-vax` | a `__.SYMDEF` member, first in the archive |
| `sysv-portable` | a `/` member, first |
| `sysv1` (`<ar>`) | a directory embedded in the archive header |

You need it after building or changing a library, unless the change already
maintained the index:

- **`vax11-ar rs libc.a *.o`** creates the library *and* runs `vax11-ranlib` on
  it (the `s` modifier). This is the usual one-step build.
- **`vax11-ar r libc.a foo.o` then `vax11-ranlib libc.a`** — the two-step form; a
  plain `ar` edit leaves the old index stale (or absent), so re-run `ranlib`.
- **System V archives** (`sysv-portable`/`sysv1`) are re-indexed automatically by
  every `vax11-ar` edit, because the `/` index is intrinsic to that format — you
  rarely call `ranlib` on them by hand.

`vax11-ranlib archive` is exactly what `vax11-ar s archive` does; they are two
front ends to the same work.

---

## 3. What gets indexed

A symbol is entered in the directory if it is **external and defined in this
member**:

- an **external, defined** symbol (a function or global the member provides) —
  indexed;
- an **external undefined** symbol — *not* indexed: it is a *reference*, and
  indexing it would make `ld` pull in a member that cannot satisfy anything;
- a **common block** (undefined-external with a non-zero size) — indexed: it
  *does* define storage and has to be findable;
- a **debug / local** symbol — not indexed.

This is the classic BSD `ranlib` rule, byte-for-byte. The
[test suite](design.md#8-testing) pins it with a member that both defines
`_alpha` and references it from a sibling: the directory must hold three
symbols, not four.

`vax11-ranlib` reads the symbols from real VAX **a.out** objects — both the
pre-4.0 form (32V/3BSD/System III, name carried inline) and the 4.0-and-later
form (a separate string table). An **ELF** or stripped member contributes
nothing and is skipped, harmlessly.

---

## 4. Options

| option | meaning |
|---|---|
| `-t` | **touch/report**: print `archive: FORMAT, N symbols from M objects` and exit without modifying the archive |
| `-v` | **verbose** (a cross-toolchain extension; vintage `ranlib` had no flags but `-t`) |

`-t` is the safe way to ask "what would this index, and in what format?":

```
$ vax11-ranlib -t libc.a
libc.a: bsd-portable, 353 symbols from 276 objects
```

---

## 5. Reproducibility

`ranlib` stamps the directory member with a date, and by default that is the
current time — so two runs over the same input differ only in that stamp. Set
**`SOURCE_DATE_EPOCH`** (the reproducible-builds convention) to pin it, and the
output is byte-identical run to run:

```
SOURCE_DATE_EPOCH=1000000000 vax11-ranlib libc.a
```

---

## 6. Notes per universe

- **32V, 3BSD, System III had no `ranlib`** and no symbol directory — their `ld`
  scans members linearly and, in fact, would *reject* a `__.SYMDEF` member. So
  running `vax11-ranlib` on an `old-vax` archive produces an index that is useful
  only to a 4.x-or-later `ld` (including this toolchain's), never to a genuine
  32V/3BSD/System III one. It works, but that is the caveat — see
  [design §9](design.md#9-the-old-format-anachronism).
- **V7, 4.0BSD onward, Research UNIX 8–10, Ultrix** all had `ranlib` and the
  `__.SYMDEF` directory; this is its native ground.
- **NetBSD/OpenBSD (System V archives)** carry the `/` armap; their `ranlib` *is*
  `ar s` (GNU binutils). `vax11-ranlib` builds the same `/` index. The sorted
  `__.SYMDEF SORTED` variant NetBSD uses for a.out is a lookup optimisation only
  — a plain `__.SYMDEF` still links, so `vax11-ranlib`'s output is accepted.
- **System V R2** built the `/` index inside `ar` itself; there was no standalone
  `ranlib`. `vax11-ranlib` fills the same role as a separate pass.

---

## 7. Exit status

- **0** — success (including `-t`).
- **1** — an error: a missing, unreadable, or non-archive input.
- **2** — a usage error (unknown option, no archive named).

An archive with nothing to index (only non-object members) is not an error — it
gets a valid, empty directory.

---

## 8. Examples

```
# Index a freshly built library
vax11-ranlib libc.a

# One step: build and index (ar drives ranlib)
vax11-ar rs libc.a *.o

# What would it index, and as what format?
vax11-ranlib -t libc.a

# Reproducible output
SOURCE_DATE_EPOCH=1 vax11-ranlib libc.a

# Re-index several libraries
vax11-ranlib lib*.a
```

Continue to the [design document](design.md) for the directory layouts and the
internals.
