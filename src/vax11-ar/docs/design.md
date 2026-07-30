# vax11-ar — design

This document describes how `vax11-ar` is built: the archive formats it models,
how it tells them apart, the reader, the one writer every format shares, how the
seven operations are expressed on top of that writer, and the split with
`vax11-ranlib` for symbol tables. For how to *use* it, see the
[user guide](user-guide.md).

The whole tool is one file, `ar.c` (~1650 lines), plus the shared format header
`../../common/vaxar.h`. That header is shared because `vax11-ranlib` and
`vax11-ld` read the same libraries and must agree, byte for byte, on what one is.

---

## 1. Why five formats

`ar` changed shape three times under UNIX, and DEC and the BSD and System V lines
each shipped variants, so a toolchain that must open a 1979 3BSD library and a
2015 OpenBSD one needs all of them:

| enum | releases | on disk |
|---|---|---|
| `AR_OLD` | 32V, System III, 3BSD | magic `0177545`, a **binary C struct** header |
| `AR_PORTABLE` | 4.0–4.3BSD (+Tahoe/Net-1/Reno/Quasijarus), Research 8–10, all Ultrix | `!<arch>\n`, 60-byte **ASCII** headers, names truncated |
| `AR_BSDEXT` | Net/2, 4.4BSD, NetBSD/vax a.out | portable, plus `#1/<len>` inline long names |
| `AR_SYSV` | System V R2, NetBSD/vax ELF, all OpenBSD/vax | portable, plus `/`-names, a `//` string table, a `/` armap (big-endian) |
| `AR_SYSV1` | System V R1 | the transitional `<ar>` magic, a whole-archive header up front |

Every row was fixed from a distribution's own `<ar.h>` **and** the first bytes of
a real archive from the same tree; where they disagreed, the bytes won. The
provenance and the surprises (Research 8–10 are plain portable; `#1/` starts at
Net/2 not Reno; OpenBSD is System V, not BSD `__.SYMDEF`) are in the
[README](../README.md).

The formats are enumerated once, in `vaxar.h`:

```c
enum ar_fmt { AR_UNKNOWN, AR_OLD, AR_PORTABLE, AR_BSDEXT, AR_SYSV1, AR_SYSV };
```

`ar_fmt_name()` (also in the header) maps each to the `-f`/`-i` spelling.

---

## 2. The on-disk layouts

### 2.1 The ASCII header (portable family)

`AR_PORTABLE`, `AR_BSDEXT`, and `AR_SYSV` all begin `!<arch>\n` (8 bytes) and
carry one 60-byte ASCII header per member. Fields are **blank-padded and not
NUL-terminated**, which is why they are laid down with `memset(' ')` + `memcpy`
and read with a length, never `sprintf`/`strtol` on a bare buffer:

| offset | width | field |
|---:|---:|---|
| 0  | 16 | `ar_name` (decorated per format, blank-padded) |
| 16 | 12 | `ar_date` (decimal seconds) |
| 28 | 6  | `ar_uid` |
| 34 | 6  | `ar_gid` |
| 40 | 8  | `ar_mode` (octal) |
| 48 | 10 | `ar_size` (decimal) |
| 58 | 2  | `` `\n `` — the `ARFMAG` sentinel that marks a valid header |

Members are padded to an **even** offset; the pad byte is not counted in
`ar_size`, so the next header is at `offset + ((size + 1) & ~1)`
(`AR_PAD(n)` in the header).

The three portable variants differ only in the **name decoration**:

- `AR_PORTABLE` — the name sits in the 16 columns, truncated if longer.
- `AR_BSDEXT` — a name over 16 (or containing a space) is written as
  `#1/<len>`, and the real name is prepended to the member data; `ar_size` then
  covers name + data.
- `AR_SYSV` — a short name is `name/` (a trailing slash lets a name end in a
  blank unambiguously); a long name is `/<offset>`, indexing the `//` string
  table (§2.4).

### 2.2 The old VAX struct (`AR_OLD`)

The hard one, because what is on disk is *whatever the VAX compiler laid out* —
the padding is part of the ABI. Magic is `0177545` written as a 4-byte
little-endian int; each member header is 32 bytes:

```
 0  char ar_name[14]
14  (2 pad)          -- long ar_date must start on a longword
16  long ar_date
20  char ar_uid
21  char ar_gid
22  (2 pad)          -- and so must int ar_mode
24  int  ar_mode     -- the FULL st_mode, type bits and all
28  long ar_size     -- 32 bytes
```

All integers are the VAX's own **little-endian**. The same struct compiled for a
PDP-11 is 26 bytes with 16-bit ints, a 2-byte magic, and high-word-first longs;
`vax11-ar` recognises that layout and **declines it by name** rather than reading
a PDP-11 library as a damaged VAX one (§7).

### 2.3 The System V R1 header (`AR_SYSV1`)

`AR_SYSV1` opens with a 28-byte **archive** header — magic `<ar>`, a name field,
a date, and the size of the symbol directory — then a headerless directory, then
36-byte member headers. Every 4-byte field goes through AT&T's `sgetl`/`sputl`,
i.e. **big-endian**, not the VAX's order. This is the one format whose integers
are not in the byte order of the machine that wrote them, and getting it wrong is
the worst kind of wrong: plausible on small values, wild on large ones.

### 2.4 The System V index and string table

An `AR_SYSV` archive can carry two housekeeping members before the real ones:

- `//` — the **string table**, holding every name longer than 15 chars,
  `/`-terminated and `\n`-separated. A `/<offset>` member name points at a byte
  in it.
- `/` — the **symbol directory** (armap): a big-endian count, then that many
  (offset, name) pairs. Built by `vax11-ranlib`, not by `ar` (§6).

`AR_OLD`, `AR_PORTABLE`, and `AR_BSDEXT` have no `//`; their symbol table, if
any, is a `__.SYMDEF` (or `__.SYMDEF SORTED`) member, also `ranlib`'s to build.

---

## 3. Detection — two stages

The magic narrows the format; the members settle it.

```c
static enum ar_fmt detect(FILE *f);          /* by magic, coarse */
static long ar_first(FILE *f, enum ar_fmt *); /* refine + first-member offset */
```

`detect()` reads the leading bytes: `!<arch>\n` → `AR_PORTABLE` (provisional),
`<ar>` → `AR_SYSV1`, `0177545` as a 4-byte or 2-byte int → `AR_OLD` (the 2-byte
case is a PDP-11, kept only so it can be named and refused). Everything else is
`AR_UNKNOWN`, and a non-archive is refused rather than guessed at.

`AR_PORTABLE`, `AR_BSDEXT`, and `AR_SYSV` **share** `!<arch>\n`, so the magic
alone cannot tell them apart — the variant is read off what the members *do*.
`ar_first()` walks the headers until a discriminator appears:

- a `//` member, or a name ending in `/` → `AR_SYSV`;
- a `#1/` name → `AR_BSDEXT`;
- neither, to the end → plain `AR_PORTABLE`.

It must walk, not peek: an archive whose long names come only late looks plain
until you reach them, and calling it plain would truncate those names on the way
back out. `ar_first()` returns the offset of the first member (past the magic,
or past the `AR_SYSV1` directory), which every reader starts from.

---

## 4. The reader

### 4.1 One normalised member

`read_member()` turns a member of *any* format into one `struct ar_member`
(`vaxar.h`), so callers never branch on the format again:

```c
struct ar_member {
    char name[256];   /* decoration removed, NUL-terminated */
    long date; int uid, gid, mode;
    long size;        /* the member's own bytes */
    long offset;      /* where those bytes start in the file */
    long next;        /* where the next header starts */
    int  is_symtab, is_strtab;
};
```

It undoes each format's decoration: trailing blanks (portable), the trailing `/`
and `/<offset>` string-table lookup (System V), the `#1/<len>` inline prefix
(4.4). It flags the housekeeping members — `is_symtab` for `/`, `__.SYMDEF`, and
`__.SYMDEF SORTED`; `is_strtab` for `//` — so the walk can skip them. A subtle
point the reader gets right: a name field of `//` normalises to the same `/` a
bare armap does, so the two are told apart from the raw bytes, not the trimmed
name (this is also the bug `vax11-ranlib` had to fix, §6).

`load_strtab()` reads the `//` member up front, so a `/<offset>` name can be
resolved as it is met.

### 4.2 The walk

Every read command is the same traversal with a different body:

```c
static void walk(FILE *f, enum ar_fmt fmt, int argc, char **argv,
                 void (*fn)(FILE *, const struct ar_member *));
```

`walk` resolves the format (`ar_first`), loads the string table, and for each
non-housekeeping member the caller `want`ed, calls `fn` — `show` for `t`,
`print_one` for `p`, `extract_one` for `x`. This is why the format only has to be
worked out once: the operation is a callback, not a re-implementation per format.

---

## 5. The writer — one place bytes are laid down

Everything that *writes* an archive goes through a single function, so create and
every edit produce identical bytes and each format lives in exactly one place.

### 5.1 The in-memory member

```c
struct amemb {
    char name[256]; long date; int uid, gid, mode;
    const unsigned char *data;  /* payload only -- no header, no "#1/" prefix */
    long size; unsigned char *owned; /* free() if non-NULL */
};
```

An `amemb` is either a **file read in** (`amemb_read_file`, `owned` set) or a
**slice of an existing archive** (`data` points into the mapped file image,
`owned == NULL`). An operation builds an array of these and hands it to:

```c
static void write_archive(const char *arch, enum ar_fmt fmt,
                          struct amemb *m, int n);
```

`write_archive` emits the magic, then each member in the format's own shape,
reusing `put_hdr_f()` (the 60-byte ASCII header from explicit fields) for the
portable family. For `AR_SYSV` it makes a first pass to build the `//` table from
the names over 15 chars, writes it, then writes members named `/<offset>` or
`name/`. For `AR_BSDEXT` it writes `#1/<len>` + name inline for a long name and
pads on the *whole* member (name + data) — the one thing an earlier streaming
writer got wrong, shifting every following member by a byte on an odd-length
name. The old streaming per-format writers are gone; the regression suite and
host-`ar` cross-checks hold `write_archive` to byte-for-byte parity with what
they produced.

### 5.2 Collecting an existing archive

`read_members()` is the mirror of `write_archive` for editing: it reads a whole
archive into an `amemb[]` (data pointing into a held copy of the file), **dropping
the housekeeping toc** — a modifying op invalidates it, and it is rebuilt
afterward if wanted (§6). Every edit uses it, so they share one code path.

---

## 6. The operations on top of the writer

| op | how it is built |
|---|---|
| `t`/`p`/`x` | `walk` + a callback (§4.2) — read-only |
| `r` | `cmd_replace`: `read_members`, replace matches / install new, `write_archive` |
| `q` | `cmd_qappend`: `read_members`, append (dups allowed), `write_archive` |
| `d` | `cmd_delete`: `read_members`, drop matches, `write_archive` |
| `m` | `cmd_move`: reorder the raw byte **slices** in place |
| create | `cmd_create`: `amemb_read_file` each argument, `write_archive` |

`r`'s merge is the classic *walk-replace-install* (`cmd_replace`): a file whose
basename matches a member replaces it in place — under `u`, only if the file is
newer; a file with no match is set aside and installed at the `a`/`b`/`i`
position, or at the end. Because it is all one `amemb` list handed to
`write_archive`, every format merges the same way, including System V (which
rebuilds its `//` table for free).

`m` is the exception that stays byte-level: a pure reorder does not re-encode
anything, so it copies the members' existing byte ranges in a new order — every
header field and pad survives untouched. (It still triggers an index rebuild for
System V, since the offsets in the armap move.)

### 6.1 Symbol tables — `ar` drives `vax11-ranlib`

`vax11-ar` does not compute symbol tables. That needs object-symbol/`nlist`
knowledge, which already lives in `vax11-ranlib`, so `ar` **calls it**:

```c
static int  want_index(enum ar_fmt fmt) { return Mksym || fmt==AR_SYSV || fmt==AR_SYSV1; }
static void run_ranlib(const char *arch); /* fork + exec vax11-ranlib */
```

After a modifying op, `want_index()` decides whether to run it: **always for the
System V forms** (whose consumers keep the `/` index maintained), and on explicit
`s` for the BSD forms (where `ranlib` was always a separate, opt-in step). This
is the same division of labour every universe used, wired the way that suits a
cross-toolchain — historically BSD's `ranlib` shelled out to `ar` to splice in
`__.SYMDEF`; here `ar` calls `ranlib`. It is found next to `ar`'s own binary
(from `argv[0]`), else on `PATH`.

`vax11-ranlib` rebuilds the index in whatever form the archive is
(`__.SYMDEF`, or the big-endian `/` armap). Closing the System V `d`/`q` gap
exposed a latent bug there: rebuilding the `/` armap, it dropped the `//` string
table along with the old index, dangling every long name. It now captures the
`//` range, counts it into the member base offset, and re-emits it between the
armap and the members — verified idempotent on a real OpenBSD/vax library.

---

## 7. The old format, and the PDP-11 decline

`AR_OLD` is the awkward member of the set precisely because it is a struct, not a
byte layout (§2.2). The VAX-vs-PDP-11 ambiguity is resolved from the **magic
width**: 4 bytes on the VAX, 2 on the PDP-11. `vax11-ar` reads the 32-byte VAX
layout and, on meeting the 26-byte PDP-11 one, refuses it with a clear message.
It recognises **both** pre-VAX old magics so it can name them rather than call
them garbage: `0177545` as a 2-byte word is a PDP-11 archive, and `0177555` is
the older 6th-Edition one (V7's `arcv(1)` converted those to `0177545`). Neither
is read — both predate the VAX — but a diagnostic that says *which* ancient
format it met beats "not an archive". A survey of every `.a` in the reference
trees found only these plus the five supported formats; there are no GNU thin
archives or other magics in the VAX corpus.
This is not pedantry: System III and V7 shipped their main libraries built on the
PDP-11 side (a VAX `ld` could not have linked them anyway), while the *format* for
those universes is still `old-vax` — the same tree's VAX-built archives (e.g.
System III's `usr/src/rje/*.a`) read fine. Reading a PDP-11 archive as VAX would
silently produce garbage offsets, so naming and declining it is the safe answer.

---

## 8. Safety

The tool reads untrusted vintage archives, so the reader is defensive:

- a header without the `` `\n `` sentinel ends the walk rather than being
  guessed at; a non-archive input is refused outright;
- a `#1/<len>` name length is bounds-checked against the member size and the name
  buffer before it is used to seek;
- a `/<offset>` string-table index is checked against the table length;
- member offsets advance by `AR_PAD(size)` and the walk is guarded against a
  runaway header count.

Writes are streamed in bounded buffers, and every member is padded to an even
boundary so the next header is always aligned.

---

## 9. Testing

`make check` runs a self-contained suite (`tests/run.sh`) that builds every
archive it needs, so no vintage tree has to be present. Its weight comes from
using the **host's `ar(1)` as an independent witness**: GNU `ar` writes the
System V `//` layout this tool reads but never itself emits, and it reads back
the `#1/` bsd-extended and the `d`/`q`/merge output this tool writes — so
agreement there is worth more than agreement with ourselves. Specific checks
guard the bsd-extended name+data padding, the System V `d`/`q` front-matter
rebuild, merge/position/`-u`, and `rs`-builds-a-symbol-table (which also
exercises the `vax11-ranlib` call-out). Against real archives, when present, the
reader matches the host `ar` member-for-member across every era.

---

## 10. For a maintainer

- **One format model** (`vaxar.h`), shared with `ranlib` and `ld`. Add a format
  there and in `ar_fmt_name`.
- **Read path:** `detect` → `ar_first` (refine + first offset) → `read_member`
  (normalise) / `load_strtab` → `walk` + callback. Add a read command by writing
  a callback, not a new traversal.
- **Write path:** one function, `write_archive`, from an `amemb[]`. Create and
  every edit build that list (`amemb_read_file` for files, `read_members` for an
  existing archive) and hand it over. Reproduce a format's bytes only here.
- **`m`** is the lone byte-slice reorder; everything else is a member-list
  rewrite.
- **Symbol tables belong to `vax11-ranlib`.** `ar` invokes it via
  `run_ranlib`/`want_index`; do not grow a symbol engine here.
- Hold any change to byte-for-byte parity with `make check` and the host-`ar`
  cross-checks before trusting it.
