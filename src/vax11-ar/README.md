# vax11-ar

A `ar` that reads the archive formats a VAX UNIX toolchain actually meets, and
writes the two it would produce. It exists because `ranlib` and `ld` both start
by opening a library, and neither can do that until something agrees on what a
library looks like — which, across the releases this project targets, is five
different things.

    vax11-ar t|p|x [v] archive [member ...]
    vax11-ar r [v] [-f old|portable] archive file ...
    vax11-ar -i archive

The format is **detected**, never declared. Every one of them is identifiable
from its first bytes, so making the caller say would only create a way to be
wrong. `-f` exists solely for writing, where there is a real choice.

## The formats, and which release each belongs to

| name | releases | magic | header |
|---|---|---|---|
| `old-vax` | 32V, 3BSD | `0177545` as a 4-byte int | 32-byte C struct, binary |
| `bsd-portable` | 4.0BSD–4.3BSD, **every Ultrix** | `!<arch>\n` | 60-byte ASCII |
| `bsd-extended` | 4.4BSD, Net/2 | `!<arch>\n` | portable + `#1/` long names |
| `sysv1` | System V R1 | `<ar>` | transitional |
| `sysv-portable` | System V R2 onward | `!<arch>\n` | portable + `/` names, `//` table |

Each row was established from a distribution's own `<ar.h>` **and** from the
first bytes of a real archive out of the same tree; where they disagreed the
bytes won. Two corrections came out of doing it that way:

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
that**, not the VAX layout — `unix/sys3/lib/libm.a` decodes cleanly as PDP-11
and as nothing else. `vax11-ar` identifies those and declines them by name
rather than reading them as damaged VAX archives.

## Testing

    make check

Eight checks, all building their own archives so nothing depends on a vintage
tree being present. The one that carries the most weight uses the **host's**
`ar(1)` as an independent witness: GNU `ar` writes the System V layout, and a
member name over 15 characters forces the `//` string table, so reading its
output exercises the one path this tool cannot check against itself.

Against the real archives, when they are on hand: `vax11-ar t` on Ultrix 4.5's
`libc.a` lists the same 511 members in the same order as the host's `ar`, and
an independent walk of 3BSD's `libI77.a` accounts for all 60888 bytes across
23 members.

## What is not here yet

Writing `sysv-portable` or `bsd-extended`, which would mean building a string
table and a symbol table this tool does not yet construct — half of one is
worse than none. `d`, `m` and `q`; only `r` writes, and it writes a whole
archive rather than replacing into an existing one. `__.SYMDEF` is recognised
and skipped, not generated: that is `ranlib`'s job, and it is next.
