# vax11-ranlib

Builds an archive's symbol directory, in whichever form the archive is already
written in. `ld` uses that directory to find which member defines a symbol
without opening every member; `vax11-ar` deliberately does not build one,
because that has always been this tool's job.

    vax11-ranlib [-v] archive ...
    vax11-ranlib -t archive ...     report what would be indexed, change nothing

The format is taken from the archive, not from a flag. All five that
[`vax11-ar`](../vax11-ar/) writes are supported.

## Three directories, and they disagree about nearly everything

| | BSD | System V | System V R1 |
|---|---|---|---|
| lives in | a member named `__.SYMDEF` | a member named `/` | the archive header |
| count is | **bytes** of entries | **entries** | bytes, in `ar_syms` |
| byte order | **native** (VAX) | **big-endian** | **big-endian** |
| entry | `{strx, offset}` | offset only, names follow in order | `{name[8], offset}` |
| names | a string table with a length | run together, NUL-separated | 8 bytes, blank-padded |

Two count bytes and one counts entries; one is native-endian and two are not;
two put the count in the member and one in the archive header. A directory that
is nearly right produces a link that silently misses definitions, so each is
written from its own description rather than from a shared approximation.

## What gets indexed

A symbol counts if it is external **and defined here**. An external undefined
entry is a *reference*, and indexing one would make `ld` pull in a member that
cannot satisfy it. The exception is a common block — `N_UNDF|N_EXT` with a
non-zero value — which does define storage and has to be findable.

The test suite checks exactly this: `_alpha` is defined in one member and
referenced from another, and the directory must contain three symbols, not
four.

## Two details that are easy to get wrong

**The offsets depend on a size that depends on the offsets.** The directory
names each member by its position in the *finished* archive, and inserting the
directory is what moves them. It only looks circular: every field is fixed
width, so the length depends on the symbol names alone. Measure, then place,
then fill in.

**System V R1's directory has no member header.** It sits immediately after the
archive header, and `ar_syms` is the only thing that says how long it is. A
reader that walks without skipping it reads the first symbol's name as a member
name — and eight blank-padded characters look exactly like one. `vax11-ar` had
that bug until this tool produced an archive that exposed it.

## Testing

    make check

Eleven checks. The archives are built from real VAX objects assembled by
`vax11-as`, so the symbols indexed are ones a toolchain actually emitted. The
three directory layouts are decoded by an independent reader in the test rather
than by the code that wrote them, and each offset is required to land on the
header of the member that defines the symbol. Idempotency is checked too — a
directory must be *replaced*, not prepended again, and an accumulating ranlib
still produces a working archive the first few times.
