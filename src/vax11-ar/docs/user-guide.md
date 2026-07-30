# vax11-ar — user guide

`vax11-ar` is the archive tool (`ar`) for this VAX cross-toolchain. It reads and
writes the `.a` library formats that VAX UNIX shipped across four decades, so
`vax11-ld` and `vax11-ranlib` can open any of them, and you can build or edit a
library for any target universe. It is a host program: it runs on your Linux
box and manipulates archives of VAX object files.

If you have used `ar(1)` before, it will feel familiar — the classic key-plus-
modifiers command line is preserved. What differs is that the **archive format
is detected, not declared**: you never tell it whether a library is a 1979 3BSD
`.a` or a 2015 OpenBSD one; it works that out from the bytes.

For how it works inside, see the [design document](design.md).

---

## 1. Synopsis

```
vax11-ar d|t|p|x [vo]        archive [member ...]
vax11-ar r|q     [vcusT]     [-f FORMAT] archive file ...
vax11-ar m[abi]  [v]         [posname] archive member ...
vax11-ar -i                  archive
```

The **key** is the first word, with modifiers glued onto it the way `ar` has
always taken them — `tv`, `xo`, `rcs`, `ma`. A leading dash is tolerated
(`-tv` works too), but no dash is needed.

Exactly one operation letter is required; the rest of the word is modifiers.

---

## 2. Operations

| key | does |
|---|---|
| `t` | **table** of contents — list the member names (one per line) |
| `p` | **print** the named members' contents to standard output |
| `x` | **extract** the named members as files in the current directory |
| `r` | **replace / merge** — add the files, replacing any same-named member in place |
| `q` | **quick-append** the files to the end of the archive |
| `d` | **delete** the named members |
| `m` | **move** members within the archive |

For `t`/`p`/`x`, naming no members means *all of them*. For `p`/`x` the names
are matched by basename, so `x lib.a printf.o` finds `printf.o` however its path
was stored.

`r`, `q`, `d` and `m` all work on **every** format, including the System V ones —
a System V edit rebuilds the archive's `//` long-name table (and its `/` symbol
index; see §6) rather than leaving it inconsistent.

### `r` — the workhorse

`r` **merges** into the archive rather than starting over:

- a file whose basename matches an existing member **replaces** that member, in
  place (keeping its position);
- a file with no match is **added** — at the `a`/`b`/`i` position if one is
  given (§3), otherwise at the end;
- if the archive does not exist yet, `r` **creates** it.

```
vax11-ar r libc.a printf.o scanf.o        # add or replace these two
vax11-ar ru libc.a printf.o               # replace only if printf.o is newer
vax11-ar rc -f old libfoo.a *.o           # create a 32V/3BSD-format library
```

### `q` — quick-append

`q` appends the files to the end **without** checking for or replacing an
existing member of the same name, so it can leave duplicates. Use it when you
know the names are new (it is the traditional fast path for building a library
from scratch). On a nonexistent archive it creates one.

### `d` — delete

```
vax11-ar dv libc.a badmod.o              # remove badmod.o, -v names what went
```

### `m` — move / reorder

```
vax11-ar ma flsbuf.o libc.a exit.o cleanup.o   # move these to just after flsbuf.o
vax11-ar m libc.a foo.o                          # move foo.o to the end
```

Order can matter for a library that is linked without a symbol index (an
old-format or un-`ranlib`'d one), because `ld` then scans front to back.

---

## 3. Modifiers

| mod | with | meaning |
|---|---|---|
| `v` | any | **verbose** — name each member as it is added/deleted/extracted; `tv` gives an `ls -l`-style long listing |
| `o` | `x` | restore each extracted file's **modification time** from the archive |
| `u` | `r` | **update** — replace a member only if the incoming file is *newer* |
| `s` | `r`/`q`/`d`/`m` | build the **symbol table** afterward (runs `vax11-ranlib`; §6) |
| `a` | `r`/`m` | position **after** `posname` |
| `b`, `i` | `r`/`m` | position **before** `posname` |
| `T` | `r`/`q` | for `bsd-extended`, **truncate** a long name to 15 chars instead of writing `#1/…` |
| `c` | `r`/`q` | *create quietly* — accepted, and a no-op (`r`/`q` create anyway) |
| `l`, `n` | any | accepted for compatibility with the vintage `ar`s; no effect |

`a`/`b`/`i` take a **position name** as the first non-flag argument:
`vax11-ar rb strlen.o lib.a strcpy.o` inserts `strcpy.o` just before `strlen.o`.

---

## 4. Formats, and choosing one to write

Reading needs no format flag — the tool identifies the archive from its first
bytes and (for the `!<arch>` family) from what its members look like. The five
formats and the releases that use them:

| `-f` name | releases | notes |
|---|---|---|
| `old-vax` | 32V, System III, 3BSD | binary header, magic `0177545` |
| `bsd-portable` | 4.0–4.3BSD (Tahoe, Net/1, Reno, Quasijarus), Research UNIX 8–10, all Ultrix | `!<arch>`, names truncated at 15 |
| `bsd-extended` | Net/2, 4.4BSD (Lite1/Lite2), NetBSD/vax a.out | `bsd-portable` + `#1/…` long names |
| `sysv-portable` | System V R2, NetBSD/vax ELF, OpenBSD/vax | `!<arch>` + `/`-terminated names + `//` string table, big-endian index |
| `sysv1` | System V R1 | the transitional `<ar>` magic |

**Writing** is the only time you choose. `-f FORMAT` selects it; the default is
`bsd-portable`. So: which one for which universe?

| you are building for | use |
|---|---|
| 32V, 3BSD, System III (VAX) | `-f old-vax` |
| 4.0–4.3BSD, Ultrix, Research 8–10 | *(default)* `-f bsd-portable` |
| Net/2, 4.4BSD | `-f bsd-extended` |
| System V R2, NetBSD ELF, OpenBSD | `-f sysv-portable` |
| System V R1 | `-f sysv1` |

The names `old`, `portable`, `sysv` are accepted as short spellings of
`old-vax`, `bsd-portable`, `sysv-portable`.

`-f` matters only for a *new* archive. Editing an existing one (`r`/`q`/`d`/`m`)
keeps whatever format it already is; `-f` is ignored there, except that
`-f bsd-extended` will upgrade a short-named `bsd-portable` archive so a newly
added long name is stored as `#1/…` rather than truncated.

---

## 5. Identify a format — `-i`

```
$ vax11-ar -i /path/to/libc.a
/path/to/libc.a: bsd-portable
```

`-i` prints the detected format and exits. It is the quickest way to answer
“what *is* this library?”, which across these universes is a real question. The
names printed are the `-f` names above, plus `unknown`.

---

## 6. Symbol tables and `vax11-ranlib`

A library's **symbol table** (its “table of contents” or armap) lets `ld` find
which member defines a symbol without scanning them all. Its form is part of the
format: `__.SYMDEF` for the BSD lineage, a `/` member with big-endian offsets for
System V. `vax11-ar` does not compute symbol tables itself — that is
`vax11-ranlib`'s job, exactly as the split has always been on BSD. Two ways it
gets built:

- **Explicitly, with `s`.** `vax11-ar rs libc.a *.o` creates the library and
  then runs `vax11-ranlib` on it; `ar s libc.a` (re)builds the index of an
  existing one. `ar` finds `vax11-ranlib` next to its own binary, else on `PATH`.
- **Automatically, for System V archives.** Because a `/` index is intrinsic to
  the System V format (its consumers expect it maintained), any modifying op on
  a `sysv-portable`/`sysv1` archive refreshes the index for you. BSD-format
  archives are re-indexed only when you ask with `s`.

Equivalently, run the indexer directly: `vax11-ranlib libc.a`. Without an index,
a BSD library still links — `ld` just scans it linearly.

---

## 7. Exit status and diagnostics

- **0** — success (including `-i`).
- **1** — an error: a missing file, an unreadable or non-archive input, a member
  named for a modifying op that is not present, a `vax11-ranlib` failure. A
  one-line `vax11-ar: …` message says what.
- **2** — a usage error (bad key/modifier, missing argument).

A PDP-11 archive is refused by name rather than misread:
`vax11-ar: PDP-11 archive (2-byte magic, 26-byte headers); this tool reads the
VAX layout`. `d`/`q` on a member that is not present is an error, so a script
can rely on the status.

---

## 8. Differences from GNU `ar`

Mostly it is a faithful classic `ar`, but worth knowing:

- **Format is detected, not chosen with a flag** on read; `-f` sets it only for
  writing. There is no GNU `--target`.
- **`-i` (identify) and `-f` (write-format) are this tool's own.** In a genuine
  BSD `ar`, `i` is a synonym of `b` (insert-before); here `i` still means
  before-position *inside a key word* (`ri`, `mi`), and standalone `-i` is the
  identify command.
- **No thin archives, no deterministic-mode flags** (`D`/`U`), no `--plugin`.
  `T` means the BSD *truncate-names* modifier, not GNU's *thin archive*.
- **`s` runs `vax11-ranlib`**; there is no folded-in symbol-table engine, and no
  capital-`S` “suppress the index” (a BSD archive simply has none unless asked).
- **`r` rewrites the whole archive** to merge (it is not an in-place splice).
  Harmless at library sizes, but it means every `r`/`q`/`d`/`m` touches the whole
  file.

---

## 9. Cookbook

```
# What is this thing?
vax11-ar -i lib.a

# List it, long form
vax11-ar tv lib.a

# Build a 4.3BSD library and index it
vax11-ar rcs libc.a *.o                      # default bsd-portable, + __.SYMDEF

# Build an OpenBSD (System V) library — index kept automatically
vax11-ar r -f sysv-portable libfoo.a *.o

# Build a 3BSD library
vax11-ar rc -f old-vax libold.a *.o

# Replace one object and refresh the index
vax11-ar rs libc.a printf.o

# Update only the objects that changed
vax11-ar ru libc.a *.o

# Pull one member out, keeping its timestamp
vax11-ar xo lib.a printf.o

# Remove a member, then re-index
vax11-ar d libc.a stale.o && vax11-ranlib libc.a

# Extract everything
mkdir unpack && cd unpack && vax11-ar x ../lib.a
```

Continue to the [design document](design.md) for the format layouts and the
internals.
