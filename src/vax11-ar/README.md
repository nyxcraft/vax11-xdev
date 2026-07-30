# vax11-ar

A `ar` that reads the archive formats a VAX UNIX toolchain actually meets, and
writes the two it would produce. It exists because `ranlib` and `ld` both start
by opening a library, and neither can do that until something agrees on what a
library looks like — which, across the releases this project targets, is five
different things.

    vax11-ar d|t|p|x [vo] archive [member ...]
    vax11-ar r|q [vcuT] [-f FORMAT] archive file ...
    vax11-ar m[abi] [v] [posname] archive member ...
    vax11-ar -i archive                 # identify the format and stop

The classic `ar` key is the first word with modifiers glued on (`tv`, `xo`,
`rc`); a leading `-` is tolerated. Operations: **r** replace/create, **q**
quick-append, **d** delete, **m** move, **t** table, **p** print, **x** extract.
Modifiers: **v** verbose, **o** restore mtime on extract, **a/b/i** position for
`m`, **T** truncate long names instead of `#1/` (bsd-extended); **c/u/l/n/s** are
accepted for command-line compatibility (see options, below). `-i` and `-f` are
this tool's own, not classic keys.

The format is **detected**, never declared. Every one of them is identifiable
from its first bytes, so making the caller say would only create a way to be
wrong. `-f` exists solely for writing, where there is a real choice.

## The formats, and which release each belongs to

| name | releases | magic | header | symbol table |
|---|---|---|---|---|
| `old-vax` | 32V, System III, 3BSD | `0177545` as a 4-byte int | 32-byte C struct, binary | none (ld scans members) |
| `bsd-portable` | 4.0BSD–4.3BSD (Tahoe, Net/1, Reno, Quasijarus), Research UNIX 8–10, **every Ultrix** | `!<arch>\n` | 60-byte ASCII, names truncated | `__.SYMDEF` (separate `ranlib`) |
| `bsd-extended` | Net/2, 4.4BSD (Lite1/Lite2), **NetBSD/vax a.out** (1.2–1.5) | `!<arch>\n` | portable + `#1/` long names | `__.SYMDEF`, or `__.SYMDEF SORTED` at Lite2/NetBSD |
| `sysv-portable` | System V R2, **NetBSD/vax ELF** (1.6–10), **OpenBSD/vax** (2.7–5.8) | `!<arch>\n` | portable + `/` names, `//` table | `/` member, **big-endian** counts/offsets |
| `sysv1` | System V R1 | `<ar>` | transitional, `<ar>`-header up front | header-embedded |

The whole set is **detected on read** and never guessed — so a build for any
universe opens its libraries with no flag. `-f` chooses only when *writing*, where
a target genuinely has a choice. Every row was established from a distribution's
own `<ar.h>` **and** from the first bytes of a real archive out of the same tree
(and, where a tree ships no built library, from its `ar`/`ranlib` source); where
they disagreed the bytes won. Notable findings from doing it that way:

- **Research UNIX 8/9/10 are plain `bsd-portable`** — their `ar` is literally
  4.1BSD's (`@(#)ar.c 4.1 10/1/80`), `__.SYMDEF`, no `#1/`. Verified against real
  `libc.a`s (v8 228 / v10 261 members, matching the host `ar` exactly).
- **The `#1/` extended format begins at Net/2, not Reno.** 4.3-Reno and
  Quasijarus still truncate long names to 15 (their `ar.h` is `5.1`, no
  `AR_EFMT1`); `#1/` first appears in the Net/2 Hugh-Smith `ar` rewrite.
- **NetBSD and OpenBSD diverge.** NetBSD/vax *a.out* is `bsd-extended` with a
  `__.SYMDEF SORTED` armap; NetBSD/vax *ELF* and **all** of OpenBSD/vax are GNU
  binutils, i.e. `sysv-portable` — a `/` symbol member with **big-endian**
  integers (confirmed byte-for-byte in a real OpenBSD 5.4/vax `POSIX.a`), never
  `__.SYMDEF`. The reader recognises `/`, `__.SYMDEF`, and `__.SYMDEF SORTED`.
- **System V R2 uses `!<arch>\n` with a `/` symbol member but *no* `//` table**
  (names truncated to 16); `<ar>` is System V *R1* only, which AT&T's own `pax`
  labels `s5r1`.

Two earlier corrections that the same method produced:

- **The old format ends at 3BSD, not "early 4BSD".** 4.0BSD's `<ar.h>` already
  says `!<arch>\n`, and its `lib/libc.a` starts with those bytes. 4.1BSD keeps
  the old definition only under `usr/old/include/ar.h`, which is what makes it
  easy to misread the tree as old-format.
- **System III is not a `<ar>` system.** Its `<ar.h>` defines `0177545`, the
  same as 3BSD. The `<ar>` magic is System V *R1*, which is what AT&T's own
  `pax` calls it where it tests for the same four bytes and comments `s5r1`.

## The old format is a struct, not a layout

That is the whole difficulty with it. What sits on the disk is whatever the
compiler laid out, so the padding is part of the ABI:

     0  char ar_name[14]
    14  (2 pad)              -- long ar_date must start on a longword
    16  long ar_date
    20  char ar_uid
    21  char ar_gid
    22  (2 pad)              -- and so must int ar_mode
    24  int  ar_mode
    28  long ar_size         -- 32 bytes
    
Confirmed against 3BSD's own `lib/liba.a`: magic `65 ff 00 00`, `rand.o` padded
to 14, a December 1979 date, mode `0100755`, size 162 — and the member's `0410`
a.out magic exactly 36 bytes in, which is only where it lands if both pads are
there.

The same struct compiled for a PDP-11 is 26 bytes, with 16-bit `int`, a 2-byte
magic, and `long` stored high-word-first. **System III's shipped libraries are
mostly that**, not the VAX layout — `unix/sys3/lib/libc.a` (and `libm`, `libF77`,
…) decode cleanly as PDP-11 and as nothing else. `vax11-ar` identifies those and
declines them by name rather than reading them as damaged VAX archives. (The
tree does hold a couple of genuine VAX old-format archives under `usr/src/rje` —
`kmcrje.d/lib/rje.a` and friends, magic `65 ff 00 00` — which read fine; so
System III is `old-vax` as a *format*, its main libraries just happen to have
been built on the PDP-11 side.) V7 is the same story: PDP-11, declined.

## Testing

    make check

Thirteen checks, all building their own archives so nothing depends on a vintage
tree being present. Several use the **host's** `ar(1)` as an independent witness:
GNU `ar` writes the System V layout with a `//` string table (a path this tool
reads but never itself produces), and it reads back the `#1/` bsd-extended and
the `d`/`q` output this tool writes — so agreement there is worth more than
agreement with ourselves. The `bsdext` check specifically guards the long-name
padding: a member whose name+data length is even while the data alone is odd used
to shift every following member by a byte.

Against the real archives, when they are on hand, the reader matches the host
`ar` member-for-member across every era: 4.0BSD 172, 4.1cBSD 291, 4.2 276, 4.3
307, Tahoe 317, Reno 343, Research-UNIX v8 228 / v10 261, and a real OpenBSD
5.4/vax `POSIX.a` — all identical counts and order to GNU `ar`; the old-vax
trees (32V 17, 3BSD 163) GNU `ar` cannot read at all. Ultrix 4.5's `libc.a`
lists the same 511 members, and an independent walk of 3BSD's `libI77.a`
accounts for all 60888 bytes across 23 members.

## What is not here yet

- **`r` replaces the whole archive**, it does not merge into an existing one:
  `ar r lib.a a.o b.o` writes a fresh `lib.a`, so the `u` (update-only) modifier
  has nothing to compare against and is accepted as a no-op. `q` (append to an
  existing archive) and `d` (delete from one) *do* edit in place. Merge-`r` is
  the main missing write mode.
- **The symbol table is `ranlib`'s job, not `ar`'s.** `__.SYMDEF` / `/` are
  recognised and skipped on read but never generated, so the `s` modifier is
  accepted and does nothing — faithful to the BSD lineage (where `ranlib`
  builds `__.SYMDEF`) but not to System V R2 or GNU/elftoolchain `ar`, where a
  modifying op refreshes the `/` index itself. `vax11-ranlib` writes the table.
- **`d`/`q` on the SysV formats are refused**, not half-done: their leading
  string/symbol front-matter would need rebuilding, which belongs with the
  symbol-table work above.
