# vax11-universe

Selects one coordinated VAX UNIX environment for the cross tools and simulator.
It resolves a name (or a historical alias) to a single canonical era and exports
`VAX11_UNIVERSE`, which `vax11-ld` (its `--universe` default) and `vax11-apsim`
both read.

```sh
vax11-universe bsd43                    # a subshell in 4.3BSD
eval "$(vax11-universe --emit bsd43)"   # or configure THIS shell in place
vax11-universe svr2 -- vax11-apsim ./a.out   # or just one command
```

- **The user-facing end of the two-axis model.** A universe is a runtime era and
  an object format; this tool owns the runtime era and carries it in one
  environment variable. `vax11-ld` stamps it into `__univ` and picks the native
  executable format; `vax11-apsim` selects the emulated-kernel ABI from it.
- **One shared table, so the names always agree.** The canonical names and every
  historical alias (`v7`→`32v`, `4.3`/`ucb`→`bsd43`, `tahoe`, `nbsd`, `obsd`, …)
  come from `../common/universes.tsv` — the *same* table `vax11-ld` and
  `vax11-apsim` resolve. A name this tool accepts is one they accept. Input is
  matched loosely (case- and `.`/`-`/`/`-insensitive); the **canonical** name is
  always what gets exported, and that is all the strict resolvers ever see.
- **Three ways in.** A configured interactive subshell (the historical
  `universe(1)`); the current shell, via `eval "$(… --emit …)"`, which also
  installs a `vax11-universe` function so switching again needs no second `eval`;
  or a single `NAME -- command` one-shot that touches no shell.
- **The fix this pass made.** After activation, the installed function routed
  everything but a few flags through `--emit`, which turned the documented
  `NAME -- command` one-shot into `--emit NAME -- command` and made the binary
  reject it. The function now sends any flag *and any `NAME -- command`* to the
  binary; only a bare `NAME` rewrites the current shell.

## Documentation

- **[User guide](docs/user-guide.md)** — the three activation modes, the options,
  names and aliases, examples.
- **[Design](docs/design.md)** — the one-axis/one-table model, canonicalize-here/
  match-exactly-there, the installed function's three-way dispatch, and the
  parity the tests prove.

## Build and test

    make          # builds ../../bin/vax11-universe
    make check    # resolves every alias, checks --list is complete, and proves
                  # the exported name reaches vax11-ld through the environment
                  # (a different __univ per universe) -- plus the one-shot fix
