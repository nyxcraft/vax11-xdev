# vax11-ar

A `ar` that reads the archive formats a VAX UNIX toolchain actually meets, and
writes any of them. It exists because `ranlib` and `ld` both start by opening a
library, and neither can do that until something agrees on what a library looks
like — which, across the releases this project targets, is five different things.

```
vax11-ar d|t|p|x [vo]    archive [member ...]
vax11-ar r|q     [vcusT] [-f FORMAT] archive file ...
vax11-ar m[abi]  [v]     [posname] archive member ...
vax11-ar -i              archive
```

The format is **detected**, never declared — every one is identifiable from its
first bytes, so making the caller say would only be a way to be wrong. `-f`
exists solely for writing, where there is a real choice.

- **[User guide](docs/user-guide.md)** — operations, modifiers, choosing a write
  format per universe, the `vax11-ranlib` split, examples.
- **[Design](docs/design.md)** — the format layouts, detection, the reader, the
  one member-list writer, and how the seven operations sit on it.

## The formats, and which release each belongs to

| name | releases | magic | header | symbol table |
|---|---|---|---|---|
| `old-vax` | 32V, System III, 3BSD | `0177545` as a 4-byte int | 32-byte C struct, binary | none (ld scans members) |
| `bsd-portable` | 4.0BSD–4.3BSD (Tahoe, Net/1, Reno, Quasijarus), Research UNIX 8–10, **every Ultrix** | `!<arch>\n` | 60-byte ASCII, names truncated | `__.SYMDEF` (separate `ranlib`) |
| `bsd-extended` | Net/2, 4.4BSD (Lite1/Lite2), **NetBSD/vax a.out** (1.2–1.5) | `!<arch>\n` | portable + `#1/` long names | `__.SYMDEF` (`__.SYMDEF SORTED` on NetBSD; Lite2 still plain) |
| `sysv-portable` | System V R2, **NetBSD/vax ELF** (1.6–10), **OpenBSD/vax** (2.7–5.8) | `!<arch>\n` | portable + `/` names, `//` table | `/` member, **big-endian** counts/offsets |
| `sysv1` | System V R1 | `<ar>` | transitional, `<ar>`-header up front | header-embedded |

Every row was established from a distribution's own `<ar.h>` **and** from the
first bytes of a real archive out of the same tree (and, where a tree ships no
built library, from its `ar`/`ranlib` source); where they disagreed the bytes
won. Notable findings from doing it that way:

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
- **The old format ends at 3BSD, not "early 4BSD".** 4.0BSD's `<ar.h>` already
  says `!<arch>\n`, and its `lib/libc.a` starts with those bytes; 4.1BSD keeps
  the old definition only under `usr/old/include/ar.h`.
- **System III's shipped libraries are mostly PDP-11**, not the VAX old-format
  layout, so `vax11-ar` declines them by name (V7 too); the *format* for those
  universes is still `old-vax`, and the same tree's VAX-built archives read fine.
  See [design §7](docs/design.md).

## Testing

    make check

Sixteen self-contained checks (they build their own archives), several using the
**host's `ar(1)`** as an independent witness — GNU `ar` writes the System V `//`
layout this tool reads but never emits, and reads back the `#1/` and `d`/`q`/
merge output this tool writes. Against real archives, the reader matches the host
`ar` member-for-member across every era (4.0BSD 172, 4.2 276, 4.3 307, Tahoe 317,
Reno 343, Research v8 228 / v10 261, Ultrix 4.5 511, OpenBSD `POSIX.a`); the
old-vax trees (32V 17, 3BSD 163) GNU `ar` cannot read at all.
