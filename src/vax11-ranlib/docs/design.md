# vax11-ranlib — design

This document describes how `vax11-ranlib` builds an archive's symbol directory:
the three on-disk directory formats, how it reads symbols out of the object
members, what it indexes, and the measure-place-fill rewrite that inserts the
directory without breaking the offsets it contains. For how to *use* it, see the
[user guide](user-guide.md).

The tool is one file, `ranlib.c` (~650 lines). It shares the archive-format
model with [`vax11-ar`](../../vax11-ar/) through `../../common/vaxar.h`, and reads
object symbols through `../../common/vaxobj.h` (the `vo_*` a.out/ELF reader that
`nm`, `size`, and the others use too), so the two kinds of knowledge each live in
one place.

---

## 1. The job

`ld` resolving a library does one of two things: scan every member's symbol table
in turn, or consult a **symbol directory** at the front that maps each exported
symbol to the member that defines it. The directory is what makes linking a large
`libc.a` fast. Its form is part of the archive format, and the three families
disagree about nearly everything:

| | BSD | System V | System V R1 |
|---|---|---|---|
| lives in | a member named `__.SYMDEF` | a member named `/` | the archive header |
| leading count is | **bytes** of entries | **entries** | **entries**, in `ar_syms` |
| byte order | **native** (VAX little-endian) | **big-endian** | **big-endian** |
| an entry | `{ strx, offset }` | offset only, names follow in order | `{ name[8], offset }` |
| the names | a string table with a length | run together, NUL-separated | 8 bytes, blank-padded |

Two of those count bytes and one counts entries; one is native-endian and two
are not; two put the count in the member and one in the archive header. A
directory that is *nearly* right produces a link that silently misses
definitions, so each is written from its own description, never a shared
approximation.

---

## 2. The three directory layouts (byte-exact)

Each was fixed against the vendor `ranlib`/`ar` source and a real archive from
the same tree.

### 2.1 BSD — `__.SYMDEF`

A member named `__.SYMDEF` (`RANLIBMAG`, 9 chars, blank-padded in the 16-byte
name; mode `0100644`, as 4.x `ranlib` stamped it), placed **first**. Its payload,
all in **VAX little-endian**:

```
int32   size of the entry array, in BYTES  (= Nsym * 8, not a count of entries)
Nsym × { int32 ran_strx;    // byte offset into the string table below
         int32 ran_off; }   // offset of the DEFINING member's header
int32   size of the string table, in bytes
char[]  the string table: the names, NUL-terminated, in entry order
```

The subtlety that bit: this string table is **self-contained** — its size word
precedes it and **byte 0 is a real name byte** (the first symbol's, with
`ran_strx = 0`). It is *not* an a.out string table, whose byte 0 is a reserved
length; conflating the two shifts every `ran_strx` by one and grows the table a
byte (link-harmless, but not the bytes 4.2–4.4BSD `ranlib` wrote). Entries are in
scan order — **not** sorted. NetBSD's sorted `__.SYMDEF SORTED` (a 16-byte member
name, genuinely name-ordered for a binary search) is an optional optimisation
that `ld` also accepts unsorted; `vax11-ranlib` writes the plain form.

### 2.2 System V — `/`

A member named `/`, placed **first** (before any `//` long-name table and the
real members; mode `0`, as SVR2 `ar` and GNU `ranlib` stamp it). Payload, in
**big-endian**:

```
uint32  Nsym                         // a count of ENTRIES this time
Nsym ×  uint32 offset                // the defining member's header, absolute
char[]  the names, NUL-separated, in the SAME ORDER as the offsets
```

The name and offset are tied together only by position — there is no index in
the entry. No sort is required; `ld` reads the whole armap into its own
structure. `vax11-ranlib` preserves any following `//` string table across the
rebuild (§6).

### 2.3 System V R1 — `<ar>`

The `<ar>` archive begins with a 28-byte header whose `ar_syms` field (a
**big-endian count of entries**, per AT&T's own 5.0 archive header) delimits a
**headerless** directory that follows immediately. Each entry, big-endian:

```
char[8]  sym_name, blank-padded (not NUL-terminated)
uint32   sym_ptr, the symbol's archive position
```

`ar_syms` being a count, not a byte size, is the one field to get right here; the
directory is `ar_syms × 12` bytes. This is the only format that puts the count in
the archive header rather than in the directory member, and (with the two SysV
forms) one of the ones whose integers are not in the byte order of the machine
that wrote them.

---

## 3. Reading a member's symbols

`scan_member()` pulls the exported symbols from one object, through the shared
`vo_*` reader:

```c
if (!vo_detect(b, size, &e) || e.fmt == VO_ELF32 || !e.syms)
        return 0;               /* not a VAX a.out, or stripped */
n = vo_nsyms(&e);
for (i = 0; i < n; i++) { vo_sym_at(b, size, &e, i, &sy); ... }
```

The a.out symbol table changed shape at 4.0BSD, and `vo_*` hides both: the
**pre-4.0** form (32V, 3BSD, System III) carries eight bytes of name **inline** in
a 16-byte entry with no string table; the **4.0-and-later** form is a 12-byte
`nlist` indexing a separate string table. Parsing only the 4.x form would index
*nothing* for a 32V member — and a well-formed but empty directory is worse than
none, because `ld` believes it. ELF members and stripped members yield no symbols
and are skipped.

---

## 4. What counts — the qualification

```c
if (!(sy.type & VO_N_EXT) || (sy.type & VO_N_STAB))   continue;  /* not external, or debug */
if ((sy.type & VO_N_TYPE) == VO_N_UNDF && !sy.value)  continue;  /* undefined reference */
addsym(sy.name, memoff);                                          /* keeps common (undef, value!=0) */
```

External **and defined**: a plain undefined entry is a *reference* and is dropped
(indexing it would make `ld` pull a member that satisfies nothing); a common
block (`N_UNDF|N_EXT` with a non-zero value) *does* define storage and is kept;
debug/STAB entries are dropped. This is byte-for-byte the 4.0–4.3 / v8–v10 vendor
`ranlib` rule.

Collected symbols accumulate in one growable array:

```c
struct sym { char *name; long memoff; };  /* memoff = the defining member's header */
```

---

## 5. The offset that depends on a size that depends on the offset

The directory names each member by its offset **in the finished archive**, and
inserting the directory is what moves the members — so the offsets seem to depend
on a size that depends on the offsets. It only looks circular: every field is
fixed width, so the directory's *length* depends on the symbol **names** alone.
So `do_archive` measures, then places, then fills in:

1. `dir_len(fmt)` — the directory's byte length, from the names.
2. `base` — where the first real member lands: magic + directory (+ its member
   header for the BSD/SysV forms) + any preserved `//` table.
3. build the directory (`build_bsd`/`build_sysv`/`build_sysv1`), writing each
   `ran_off`/offset as `memoff + base`.
4. write: magic, the directory (with its member header, except `sysv1`), the
   preserved `//`, then the members verbatim from `first`.

An existing directory at the front is **skipped** on the way through (`first`
advances past any housekeeping member), which is what makes a second run a
replace rather than an accumulation.

---

## 6. Preserving the System V `//` table

For a System V archive, the housekeeping at the front is *two* members — the `/`
armap and the `//` long-name string table — and only the first is rebuilt. The
`//` table must be **carried through**, because the members' `/<offset>` names
point into it. `do_archive` captures the `//` member's byte range while skipping
the front matter (told apart from the `/` armap by its raw name, since the reader
normalises both to `"/"`), counts its length into `base`, and re-emits it between
the new armap and the members. Dropping it — the bug this guards, once real —
dangles every long name.

---

## 7. Byte order is not cosmetic

`ple32`/`le32` write the BSD directory in the VAX's own little-endian (a BSD
archive was never meant to leave the machine). `pbe32`/`be32` write the two
System V directories big-endian, through what were AT&T's `sputl`/`sgetl`
machine-independent accessors — the SysV armap on a real OpenBSD/vax archive is
genuinely big-endian even though the VAX is not. Mixing them up produces numbers
that look almost right on small values and wildly wrong on large ones, which is
the worst way to be wrong; the count-in-bytes-vs-entries axis compounds it.

---

## 8. Reproducibility

`ranlib` stamps the directory member's date. By default that is `time(0)`, so two
runs differ only there; honouring `SOURCE_DATE_EPOCH` (the reproducible-builds
convention) pins it and makes the output byte-identical run to run — which is
also what lets the idempotency test compare two runs directly.

---

## 9. The old-format anachronism

`vax11-ranlib` can write a `__.SYMDEF` into an `old-vax` archive, but that is a
cross-toolchain convenience with a sharp edge. **32V, 3BSD, and System III
shipped no `ranlib`** and no symbol directory; their `ld` parses *every* member
as an object, so it would meet the `__.SYMDEF` member, fail its magic-number
check, and abort the link. An old-format index is therefore meaningful only to a
4.x-or-later `ld` that knows to skip `__.SYMDEF` (as the pre-4.0 archives kept
under 4BSD's `usr/old` were), never to a genuine 32V/3BSD/System III one. The
capability is kept — it exercises the reader's inline-name path and it is a real
historical artifact — but with that caveat stated at the code and here.

---

## 10. Testing

`make check` builds its archives from **real VAX objects assembled by
`vax11-as`**, so the symbols indexed are ones a toolchain actually emitted. The
weight is in decoding the three directories with an **independent** reader in the
test — not the code that wrote them — and requiring each offset to land on the
header of the member that defines the symbol. Specific checks pin: the
three-not-four qualification (a defined-and-referenced symbol counted once); the
BSD count-in-bytes vs SysV count-in-entries vs `<ar>` count; the vendor-faithful
details this audit corrected (first `ran_strx == 0`, `__.SYMDEF` mode `100644`,
`/` armap mode `0`); the pre-4.0 inline-name path resolving through the index; a
non-object member indexing to nothing; idempotency; and `SOURCE_DATE_EPOCH`
control.

---

## 11. For a maintainer

- **Formats live in `vaxar.h`** (shared with `ar`/`ld`); the object reader in
  `vaxobj.h` (shared with `nm`/`size`). Don't grow either here.
- **Read → qualify → collect → rewrite:** `scan_member` (via `vo_*`) →
  the external-and-defined filter → `addsym` → `do_archive`.
- **`do_archive` is measure-place-fill:** `dir_len`, then `base`, then a
  `build_*` writing `memoff + base` offsets, then write with the `//` preserved.
- **One builder per format**, each from its own byte description (§2) — the count
  units and byte orders differ; do not share a writer.
- Hold any change to the byte layouts against `make check`, whose decoders are
  independent of the writers, and against a real vendor archive's `od`.
