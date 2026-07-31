# vax11-universe — design

`vax11-universe` is the user-facing end of the toolchain's **universe** model. It
resolves a name (or a historical alias) to one canonical VAX UNIX era and exports
`VAX11_UNIVERSE`, which every other tool reads. For how to *use* it, see the
[user guide](user-guide.md).

---

## 1. One axis, one table

A universe is two independent things (see the [cc design](../../vax11-cc/docs/design.md)):
the **runtime era** and the **object format**. `vax11-universe` owns exactly one of
them — the runtime era — and it carries it in a single environment variable,
`VAX11_UNIVERSE`. `vax11-ld` reads it (the `--universe` default) to stamp `__univ`
and pick the native executable format; `vax11-apsim` reads it to select the
emulated-kernel ABI; `vax11-cpp`/`vax11-cc` propagate it to their passes.

The names and aliases all come from **one shared table**,
`src/common/universes.tsv` (compiled to `universe.h`). `vax11-universe` builds its
list from `UNIVERSE_TABLE`/`UNIVERSE_ALIASES`; `vax11-ld`'s `univ_find` and
`vax11-apsim`'s `univ_apply` read the *same* macros. So a name this tool accepts
resolves to a canonical the others consume — the parity is structural, not a
coincidence to be maintained by hand, and the test suite proves it end to end.

---

## 2. Canonicalize here, match exactly there

The tool's own matching is deliberately **loose**: `same()` compares
case-insensitively and ignores `.`, `-`, and `/`, so `BSD-4.3`, `4.3`, and `bsd43`
all land on the same era. But `vax11-universe` never hands that loose spelling to
anyone — it resolves it to the **canonical** table name and exports *that*.
`vax11-ld` and `vax11-apsim` match with plain `strcmp`, and they only ever see the
canonical name, so the convenience spelling can never reach a resolver that would
reject it. Loose in, canonical out.

---

## 3. Three ways to enter a universe

A process cannot change its parent shell, which shapes the whole interface:

- **A configured subshell** (`vax11-universe NAME`) — the historical `universe(1)`
  behavior. A temporary rc file exports `VAX11_UNIVERSE`, prefixes `PS1` with
  `[vax11:NAME]`, and installs the function below; the shell runs interactively
  until you exit, which restores the parent environment.
- **In-place, via eval** (`eval "$(vax11-universe --emit NAME)"`) — `--emit` writes
  those same shell commands to stdout instead of spawning a shell, so `eval`
  applies them to the **current** shell. This also installs a `vax11-universe`
  function and alias, so a later bare `vax11-universe NAME` switches the current
  shell again with no second `eval`.
- **One command** (`vax11-universe NAME -- cmd …`) — forks a child with
  `VAX11_UNIVERSE=NAME` set and execs `cmd`; no shell is entered or modified.

Every path exports the **canonical** name (`u->name`), including the `PS1` label,
so what you see is what the rest of the toolchain resolves.

---

## 4. The installed function's dispatch

The one subtle part. Once `eval "$(… --emit …)"` has installed the
`vax11-universe` function, that function — not the binary — is what the name now
runs, and it must tell three cases apart:

| you type | must happen |
|---|---|
| `vax11-universe NAME` | rewrite **this** shell (eval of `--emit NAME`) |
| `vax11-universe --show` / `--list` / `--emit …` / `-h` | run the **binary** |
| `vax11-universe NAME -- cmd` | run the **binary**'s one-shot (child, this shell untouched) |

The trap: an early version routed everything that was not a recognized flag
through `--emit "$@"`. That turned `vax11-universe svr2 -- cmd` into
`--emit svr2 -- cmd`, which the binary rejected (`unknown universe: --emit`) — the
documented one-shot form worked from the binary but broke through the very
function the binary installs. The dispatch now sends any empty-or-`-*` first word,
**and any argument list containing `--`**, straight to the binary; only a bare
`NAME` reaches the `--emit`/`eval` path. This is the `oneshot-fn` regression test.

---

## 5. Testing

`make check` (`tests/run.sh`) asserts the behaviors, not the bytes:

- **`aliases`** — every one of the shared table's historical aliases resolves,
  through `--emit`, to exactly the canonical the table names.
- **`complete`** — `--list` enumerates every universe the table defines, no more
  and no fewer.
- **`parity`** — the decisive one: for every canonical universe,
  `vax11-universe NAME -- vax11-ld …` (no `--universe` flag) links the probe
  object, proving `vax11-ld` consumed `VAX11_UNIVERSE` from the environment; and
  the stamped `__univ` **varies** across universes, proving the name drove the
  era rather than being ignored.
- **`oneshot-fn`** — the §4 bug: the one-shot form runs its command with the
  universe set *and* leaves the current shell unchanged, through the installed
  function.
- **`emit`/`switch`/`command`/`show`/`invalid`** — the activation modes and the
  rejection of an unknown name.

---

## 6. For a maintainer

- **Never enumerate universes here.** Names and aliases come from the shared
  table; adding a universe there makes it appear in `--list`, resolve as an
  alias, and stay in parity with ld/apsim automatically.
- **Export the canonical, always.** The loose `same()` is an input convenience;
  everything downstream matches with `strcmp`, so what leaves this tool — env and
  `PS1` alike — must be `u->name`.
- **The function is not the binary.** A change to the argument grammar has to be
  made in *both* `main()` and the emitted `_vax11_universe` function, or the two
  drift (which is exactly how the one-shot broke). `oneshot-fn` guards it.
