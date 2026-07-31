# vax11-universe — user guide

`vax11-universe` selects one coordinated VAX UNIX environment for the cross
tools and the simulator. It resolves a name (or a historical alias) to a single
canonical era and exports `VAX11_UNIVERSE`, which `vax11-ld` (its `--universe`
default) and `vax11-apsim` both read. For how it works, see the
[design document](design.md).

---

## 1. Synopsis

```
vax11-universe                       # print the active universe (or "unset")
vax11-universe --show
vax11-universe --list                # the accepted canonical names
vax11-universe NAME                  # start a subshell in universe NAME
vax11-universe NAME -- command ...   # run one command in universe NAME
vax11-universe --emit NAME           # print shell code to eval (in-place)
```

---

## 2. Three ways to enter a universe

**A subshell** — the simplest. Starts an interactive shell whose prompt is
prefixed `[vax11:NAME]` and whose environment carries `VAX11_UNIVERSE`; exit it to
return to where you were.

```sh
vax11-universe bsd43
```

**The current shell** — evaluate the emitted code, and this shell is configured
in place (no subshell):

```sh
eval "$(vax11-universe --emit bsd43)"
```

That also installs a `vax11-universe` shell function, so switching again needs no
second `eval`:

```sh
vax11-universe sys3
vax11-universe --show      # sys3
```

**One command** — run a single command in a universe without entering or
modifying any shell:

```sh
vax11-universe svr2 -- vax11-apsim ./a.out
```

This form works identically whether or not you have activated the shell function.

---

## 3. Options

| form | meaning |
|---|---|
| *(no args)* / `--show` | print the active `VAX11_UNIVERSE`, or `unset` |
| `--list` | list the canonical universe names and their descriptions |
| `NAME` | start an interactive subshell configured for `NAME` |
| `NAME -- command …` | run `command` with `VAX11_UNIVERSE=NAME`, in a child |
| `--emit NAME` | print shell code (for `eval`) that configures the current shell |
| `-h` / `--help` | usage |

`NAME` is any canonical universe or historical alias. Names are matched
case-insensitively and ignoring `.`/`-`/`/`, so `4.3`, `BSD-4.3`, and `bsd43` are
the same; whatever you type, the **canonical** name is what gets exported.

---

## 4. Names and aliases

`vax11-universe --list` prints the canonical names (`sys3`, `32v`, `bsd42`,
`bsd43`, `ultrix`, `netbsdaout`, `openbsd`, …). Historical spellings resolve to
them — for example `v7`→`32v`, `sysv`/`att`→`svr2`, `4.3`/`ucb`→`bsd43`,
`tahoe`→`bsd43tahoe`, `nbsd`→`netbsd`, `obsd`→`openbsd`. The full alias set is the
one the whole toolchain shares, so any name `vax11-universe` accepts is one
`vax11-ld` and `vax11-apsim` accept too.

Convenience aliases `vax11-32v`, `vax11-bsd` (4.3BSD), and `vax11-sysv` (SVR2) are
installed alongside the function when you activate a universe in the shell.

---

## 5. Examples

```sh
# build and run a program as 4.3BSD would, without changing your shell:
vax11-universe bsd43 -- sh -c 'vax11-cc -o hello hello.c && vax11-apsim ./hello'

# drop into an OpenBSD/VAX a.out environment:
vax11-universe openbsd
[vax11:openbsd] $ vax11-ld -o prog crt0.o prog.o -lc   # a MID_VAX-tagged a.out

# configure the current shell, then switch eras in place:
eval "$(vax11-universe --emit 32v)"
vax11-universe --show      # 32v
vax11-universe sys3        # now System III, same shell
```

---

## 6. Exit status

Zero on success. `2` for an unknown universe or a malformed invocation (with a
diagnostic and usage). A `NAME -- command` run returns the command's own status
(or `128 + signal` if it was killed).
