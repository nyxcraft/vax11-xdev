# vax11-cc

The Berkeley C compiler **driver** — `cc` (SCCS 4.21, the 4.4BSD `old/cc`, CSRG's
final revision) — as a cross driver.

    vax11-cc [-c -S -E -O -g -p -w -J] [-Dname[=def]] [-Idir] [-Ldir]
             [-o outfile] [--universe=ERA | -u ERA] [--std=ERA] file ...

It compiles nothing itself: it parses the options and runs the passes in order,
handing each the right arguments.

    cpp  →  ccom (vax11-pcc)  →  c2  →  as  →  ld

This is a faithful port of the 1990 driver; the changes from it are only what
makes it *cross* and one universe-aware.

- **No compiled-in paths.** Berkeley's cc named every pass as an absolute path
  (`/usr/old/libexec/ccom`, …). This one finds them relative to itself — a
  sibling `vax11-cpp`/`vax11-pcc`/`vax11-c2`/`vax11-as`/`vax11-ld`, or an
  environment override per pass — so the toolchain runs from wherever it was
  unpacked, and a `foo-cc` copy drives its own `foo-*` family. There is no
  fallback path, because a fallback is a hardcoded path that waits for the
  interesting case to be wrong.
- **Universe-aware, on two axes.** `--universe=ERA`/`-u ERA` (or the
  `VAX11_UNIVERSE` the `vax11-universe` command exports) is the **runtime era**:
  cc propagates it to the passes through the environment, so `ld` stamps `__univ`
  (making the binary *behave* as that era against the one universal `vax11-libc`)
  **and writes the executable in that era's native format** — OMAGIC/NMAGIC/
  ZMAGIC, the era's data page and symbol-table shape — so the target's own kernel
  loads it. The intermediate objects and the libc stay one universal format so
  they link; only the final image goes native. `--std=ERA` is the separate
  intermediate-**object** format axis (byte-exact reproduction), never derived
  from the universe.
- **The CSRG line, with `-J`.** SCCS 4.21, plus 4.3BSD-Quasijarus's `-J` (jumps,
  not relaxed branches), and `$TMPDIR` for intermediates.

## Documentation

- **[User guide](docs/user-guide.md)** — the options, the pipeline, pass
  discovery, and the `--universe` / `--std` axes.
- **[Design](docs/design.md)** — no compiled-in paths, the cross changes, the
  two-axis universe model and why the object format stays universal, and the
  link path.

## Build and test

    make          # builds ../../bin/vax11-cc
    make check    # 11 checks: pass discovery, the -c/-S/-E/-O stages, the
                  # link-and-run path, and the universe (propagation + uniform
                  # object format)

The driver is `cc.c`; `toolpath.h` is how it locates the rest of the toolchain.
