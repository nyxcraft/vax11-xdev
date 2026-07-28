# vax11-universe

`vax11-universe` selects one coordinated VAX UNIX environment for the xdev
tools and simulator.  With a universe name it starts an interactive subshell:

```sh
vax11-universe bsd43
```

The prompt is prefixed with `[vax11:bsd43]` and `VAX11_UNIVERSE` is exported for
the toolchain -- vax11-ld (its `--universe` default) and vax11-apsim both resolve
that one name.  Exit the subshell to restore the parent environment.

To activate the current shell instead, evaluate the emitted POSIX shell code:

```sh
eval "$(vax11-universe --emit bsd43)"
```

That installs a shell function and alias named `vax11-universe`.  Subsequent
changes therefore affect the same shell without another `eval`:

```sh
vax11-universe sys3
vax11-universe --show
```

Convenience aliases `vax11-32v`, `vax11-bsd` (4.3BSD), and `vax11-sysv`
(SVR2) are installed as well.

One command can be run without entering or modifying a shell:

```sh
vax11-universe svr2 -- vax11-apsim ./a.out
```

Use `--list` for the accepted canonical names.  Historical spellings such as
`4.3`, `ucb`, `att`, `sysv`, `v7`, and `nbsd` are accepted as aliases.
