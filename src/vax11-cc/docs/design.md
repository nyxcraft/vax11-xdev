# vax11-cc — design

This document explains what `vax11-cc` is, the ways it was made a *cross* driver
without changing what it does, and how it fits the toolchain's universe model.
For how to *use* it, see the [user guide](user-guide.md).

The source is `cc.c` (the driver) and `toolpath.h` (how it finds the passes).

---

## 1. What it is

`vax11-cc` is the Berkeley C compiler **driver** — SCCS `4.21 6/30/90`, the
`old/cc` from 4.4BSD, which is CSRG's final revision of that program. It does
not compile anything itself: it parses the options, then runs the passes in
order and hands each the right arguments —

```
cpp  →  ccom (vax11-pcc)  →  c2  →  as  →  ld
```

— skipping stages per the flags (`-E` stops after cpp, `-S` after the compiler,
`-c` after as, `-O` inserts c2). The port is faithful: a diff against the 4.4
source is only the handful of documented changes below, each one about making a
*compiler that IS the system's compiler* into a *cross* driver that lives in
whatever directory it was unpacked into.

---

## 2. Finding the passes: no compiled-in paths

The Berkeley driver named every pass as an absolute path in `pathnames.h`
(`/usr/old/libexec/ccom`, `/usr/old/bin/as`, …). That is right for a native
compiler and wrong for a cross toolchain, so `toolpath.h` replaces it with three
sources, in order (see the header for the detail):

1. **the environment**, one variable per pass (`VAX11_CPP`, `VAX11_CCOM`,
   `VAX11_C2`, `VAX11_AS`, `VAX11_LD`, `VAX11_CRT0`, `VAX11_MCRT0`,
   `VAX11_GCRT0`) — what a build system or the test harness uses;
2. **`VAX11_TOOLDIR`**, a directory holding the passes;
3. **our own location** — `/proc/self/exe`, falling back to `argv[0]` where there
   is no `/proc`. Because `/proc/self/exe` follows a symlink to the *real*
   binary, the install's links (the `vax11-*` names in `bin/`, and the plain
   `as`/`cc`/`ld` names beside the tools) all resolve to the actual driver, so
   its passes — its siblings — are found wherever it truly lives, whether it was
   reached through `PATH` or by an explicit path to a link.

There is **deliberately no fallback path**, "because a fallback is just a
hardcoded path that waits until the interesting case to be wrong." The pass
names are built from *our own* basename up to its last `-`, so `vax11-cc` runs
`vax11-cpp`/`vax11-pcc`/…, and a *copy* installed as `foo-cc` (its own
`/proc/self/exe`) runs `foo-cpp` — two toolchains side by side can never be
crossed. The compiler proper is spelled `pcc` here (its name in this repository)
rather than Berkeley's `ccom`.

The **crt0, the library and the headers** are located the same self-relative
way, not compiled in: the startup is `<dir>/lib/crt0.o`; cc adds `-L<dir>/lib`
after the user's `-L` so `ld` resolves `-lc` from the installed `libc.a`, and
`-I<dir>/include` after the user's `-I` so `cpp` finds the matched target
headers. An installed cc thus compiles and links with no `-I`/`-L` of its own,
while each remains overridable — `VAX11_CRT0` for the startup, an explicit
`-L`/`-I` searched ahead of the built-in one.

The test suite pins all of this: it points a pass at `/bin/false` and requires
the failure (proving cc ran *that* pass, not merely *a* pass), builds a fake
`foo-*` family out of symlinks and checks the broken member is the one run, and
greps the binary for any surviving `/usr`, `/lib` or `/bin` string.

---

## 3. The other cross changes

- **`$TMPDIR`, not `_PATH_TMP`.** The intermediate files go in `$TMPDIR` if set,
  else the working directory — the caller's choice, never a hardcoded `/tmp` on
  the host.
- **`-t` requires `-B`.** Berkeley's `-t` (substitute some passes) defaulted the
  replacement directory to `/usr/new`; there is no such place here, and
  inventing one would be exactly the hardcoded path this driver exists without.
  So `-t` without `-B<dir>` is a clean error.
- **`-J`, the Quasijarus graft.** 4.3BSD-Quasijarus's cc (msokolov, 4.16/4.17)
  added `-J`: it reaches the compiler as `-XJ` and the assembler as `-J`, asking
  for jumps rather than relaxed branches all the way down. CSRG's line never had
  it; it is grafted on rather than inherited, the only functional delta on the
  Quasijarus side.

Everything else — the `-S/-o/-O/-p[g]/-f/-g/-w/-E/-P/-c/-M/-D/-I/-U/-C/-L/-d`
handling, the pipeline sequencing, the `ld -X crt0 … -lc` link line — is the
1990 driver unchanged.

---

## 4. The universe: two axes, and why they are separate

Every tool in this toolchain answers to a **universe** — a VAX UNIX era. The
critical thing cc gets right is that a universe is *two* independent properties,
and it routes each to the pass that owns it.

### The runtime era — `--universe` / `-u` / `$VAX11_UNIVERSE`

This is what makes a binary *behave* like its era and load on it. `ld` stamps
the era into the image as the absolute symbol **`__univ`**, which crt0 copies
into a cell the **one universal `vax11-libc`** reads to dispatch, at run time,
the few calls whose ABI moved between releases; and `ld` writes the final
executable in that era's **native format** (see §4.1). It is also `cpp`'s source
era (the "missing endif" check that 4.2BSD introduced) and `apsim`'s
emulated-kernel personality.

cc resolves this era from `--universe=E`/`-u E`, or from the `VAX11_UNIVERSE`
that the `vax11-universe` command exports, and **propagates it to every child
through the environment** — the same variable `cpp`, `ld` and `apsim` already
read. That is the whole mechanism: cc sets `VAX11_UNIVERSE` for its children (an
explicit flag overriding whatever was inherited) and each pass takes what it
needs from it. `cpp` gets its era, `ld` stamps `__univ` and emits native, and
the result is an era-`E` binary that runs on era-`E`.

### The object format — `--std`

`--std=E` is the *other* axis: the a.out format of the **intermediate objects** —
the magic, page rounding and symbol shape a period `as` *emitted* and `ld` reads
back. It is a byte-exact **reproduction** knob, forwarded to `as` and `ld`, and
**explicit only**; cc never derives it from the universe. It is about the objects
going *in*, not the executable coming *out*.

### 4.1 Two layers: universal objects, native executable

`vax11-libc` is **designed universal**: one `libc.a`, in one object format
(OMAGIC, BSD string-table symbols), whose era-specific behaviour is the run-time
`__univ` dispatch, not the a.out layout. Every object — the libc, crt0, and
what cc compiles — stays that one format, because a link mixes them and a mix of
`0407` and `0410`, or of two data roundings, does not produce a working image.
So `as` **ignores** `$VAX11_UNIVERSE` for the format and emits universal objects
whatever the universe.

The **executable**, though, has to be what the target era's own kernel loads and
its own `nm` reads. So `ld`, at the final link, **converts** the universal
objects into the era's native format — System III's OMAGIC with 8-char
inline-name symbols, V7/32V and 3BSD's NMAGIC, 4.0BSD-onward ZMAGIC with a
string table, each with that era's data page — while stamping `__univ` so the
universal libc still makes the era's system calls. Universal in, native out; the
conversion happens once, at the end, where nothing links against the result.

This is the model the whole pipeline shares: **`--universe`/`-u`/`$VAX11_UNIVERSE`
= the runtime era (and the executable's native format); `--std` = the
intermediate object format.** On `as` there is only the object-format axis, so it
takes `--universe`/`-u` as spellings of `--std` (never the environment); `cpp`
has only the source-era axis, so for it the two name the same thing.

---

## 5. The link path

Linking is the driver's other half, and the part nothing else in the tree
exercises — the bootstrap links by hand, and the `pcc` suite uses its own
`start.s`. cc emits `ld -X <crt0> [--std=E] [-o out] <objects> -L<libdir> -lc`
(or `-lc_p` under `-p`), with `<crt0>` chosen by profiling (`crt0.o` / `mcrt0.o`
/ `gcrt0.o`) and taken, like `libc.a`, from the `lib/` beside the installed
driver. The suite builds a tiny self-contained universe
— a crt0 that calls `main` and a one-file libc of `write`/`exit` `chmk` stubs —
drives cc all the way to a binary, and runs it under `apsim`, so a mislinked
image shows up as the wrong answer rather than merely a non-zero status.

---

## 6. Testing

`make check` (11 checks). Tests 1–7 pin the driver's pass-finding: that `-c`,
`-S`, `-E` and `-O` run the right passes (checked by their *effect* — `-O`'s
loop becomes `aoblss`, which nothing else emits), that each pass really is
selected through its environment variable (one pointed at `/bin/false` must fail
the build), that a `foo-cc` family drives `foo-*`, and that no `/usr`/`/lib`/
`/bin` path is compiled in. Tests 8–11 add the link path and the universe: a
full compile→link→run whose exit status is the program's own return; that
`--universe` stamps a distinct `__univ` per era; that the universe reaches `cpp`
through the environment (an open `#ifdef` is rejected under `bsd43` but accepted
under `32v`); and that the object format is *identical* whatever the universe —
the property the universal libc depends on.

---

## 7. For a maintainer

- **No compiled-in paths, ever.** The passes, the crt0, `libc.a` and the headers
  are all found relative to cc's real location; a fallback path is a latent bug.
  The `nopaths` test guards it.
- **The universe is runtime, the `--std` is format.** Keep them apart. cc
  propagates the universe via `$VAX11_UNIVERSE` and forwards `--std` explicitly;
  do not make cc (or `as`) derive the object format from the environment, or
  era builds stop linking the universal libc.
- **`pcc`, not `ccom`.** The compiler's name here is `pcc`; `-t`/`-B`
  substitution and pass discovery both spell it that way.
- **The port is faithful to 4.21.** New behaviour belongs behind a flag with a
  reason, as `-J` and the universe handling are.
