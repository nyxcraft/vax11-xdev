# vax11-ranlib

Builds an archive's symbol directory, in whichever form the archive is already
written in. `vax11-ld` uses that directory to find which member defines a symbol
without opening every member; `vax11-ar` deliberately does not build one, because
on the BSD lineage that has always been `ranlib`'s job.

```
vax11-ranlib [-v] archive ...     build (or rebuild) the symbol directory
vax11-ranlib -t  archive ...      report what would be indexed, change nothing
```

The format is taken from the archive, not a flag. All five that
[`vax11-ar`](../vax11-ar/) reads are supported.

- **[User guide](docs/user-guide.md)** — options, when you need it, the `ar`
  relationship, what gets indexed, per-universe notes, examples.
- **[Design](docs/design.md)** — the three directory layouts byte-for-byte, the
  object reader, the qualification rule, and the measure-place-fill rewrite.

## Three directories, and they disagree about nearly everything

| | BSD | System V | System V R1 |
|---|---|---|---|
| lives in | a member named `__.SYMDEF` | a member named `/` | the archive header |
| count is | **bytes** of entries | **entries** | **entries**, in `ar_syms` |
| byte order | **native** (VAX) | **big-endian** | **big-endian** |
| entry | `{strx, offset}` | offset only, names follow in order | `{name[8], offset}` |
| names | a string table with a length | run together, NUL-separated | 8 bytes, blank-padded |

A directory that is nearly right produces a link that silently misses
definitions, so each is written from its own description rather than a shared
approximation. Every layout was fixed against the vendor `ranlib`/`ar` source and
a real archive out of the same tree — which is what caught the string-table
offset-0, the armap member mode, and the `<ar>` `ar_syms` count-vs-bytes details
(see [design §2](docs/design.md)).

## What gets indexed

A symbol counts if it is external **and defined here**. An external undefined
entry is a *reference*, and indexing one would make `ld` pull in a member that
cannot satisfy it. The exception is a common block (`N_UNDF|N_EXT`, non-zero
value), which does define storage and has to be findable. Symbols are read from
real VAX a.out objects — both the pre-4.0 inline-name form and the 4.0+
string-table form; ELF and stripped members index to nothing.

## Testing

    make check

Fourteen checks. The archives are built from real VAX objects assembled by
`vax11-as`, so the symbols indexed are ones a toolchain actually emitted. The
three directory layouts are decoded by an **independent** reader in the test
rather than by the code that wrote them, and each offset is required to land on
the header of the member that defines the symbol. Idempotency and
`SOURCE_DATE_EPOCH` control are checked too.
