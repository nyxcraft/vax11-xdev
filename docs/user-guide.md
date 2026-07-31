# vax11-xdev — user guide

How to build VAX-11 programs on your host and run them under the simulator,
across every VAX UNIX era. For why it is built this way, see the
[design document](design.md); each tool has its own guide under
`src/<tool>/docs/user-guide.md`.

---

## 1. Build the toolchain

```sh
make                 # builds every tool into ./bin
make check           # builds, then runs every tool's suite + the apsim probe suite
make clean
```

You need a host C compiler as `cc` (gcc or clang). The tools' own sources are
pre-ANSI K&R C; `src/common/config.mk` supplies the flags that build them cleanly
on a modern host. Everything lands in `./bin` (`vax11-cc`, `vax11-as`, …); put
that on your `PATH` or call the tools by path.

---

## 2. Quick start

Compile a C program and run it, as 4.3BSD:

```sh
bin/vax11-cc --universe=bsd43 -o hello hello.c
bin/vax11-apsim --universe=bsd43 ./hello
```

`vax11-cc` is the driver — it runs `cpp → pcc → c2 → as → ld` for you. The one
thing you add over a native compile is the **universe**: the era the program
should build and run as.

---

## 3. Choosing a universe

A **universe** is a VAX UNIX era. You can name it three ways, and they agree:

```sh
vax11-cc -u bsd43 hello.c              # per command, short form
vax11-cc --universe=bsd43 hello.c      # per command, long form

eval "$(bin/vax11-universe --emit bsd43)"   # for the whole shell session
vax11-cc hello.c                            # now defaults to bsd43
vax11-apsim ./a.out                         # apsim matches it too
```

`vax11-universe --list` shows the canonical names; historical spellings are
accepted as aliases (`4.3`/`ucb`→`bsd43`, `v7`→`32v`, `sysv`→`svr2`,
`tahoe`, `nbsd`, `obsd`, …). Whatever you type, the toolchain resolves it to one
canonical era and every tool uses it. The eras span System III/V, 32V, 3BSD, 4.0
through 4.4 (Tahoe, Reno, Net/1, Net/2), Research v8–v10, Ultrix, NetBSD and
OpenBSD.

The universe sets two independent things — the **runtime era** (`--universe`) and,
separately, the **input object rounding** (`--std`, needed only when you link
objects that `vax11-as --std=` produced). See the [design](design.md).

---

## 4. The pipeline by hand

The driver is convenient; the stages are separate tools when you want to see
between them:

```sh
vax11-cpp -Dvax hello.c > hello.i          # preprocess
vax11-pcc < hello.i     > hello.s          # compile to VAX assembly
vax11-c2  < hello.s     > hello.opt.s      # peephole optimize (optional)
vax11-as  -o hello.o      hello.opt.s      # assemble to a universal object
vax11-ld  --universe=bsd43 -o hello \
          crt0.o hello.o -lc               # link, native to the era
```

`crt0.o` and `libc.a` (`-lc`) come from `src/vax11-libc` (`make` there); the same
two serve every universe — only the `--universe` on the link changes.

---

## 5. Running under apsim

```sh
vax11-apsim --universe=bsd43 ./prog arg1 arg2
VAX11_UNIVERSE=bsd43 vax11-apsim ./prog          # or via the environment
vax11-apsim -s ./prog                            # -s trace syscalls
vax11-apsim -t ./prog                            # -t trace instructions
```

`apsim` runs a genuine VAX a.out or ELF binary against the selected era's kernel
ABI. It honors `APSIM_ROOT` (a guest filesystem root), `APSIM_ENV` (guest
environment), and debugging aids `APSIM_DBG` / `APSIM_WATCH` / `APSIM_EPOCH` — see
`src/vax11-apsim/README.md`.

---

## 6. The tools

Driver and compiler chain:

| tool | what it does |
|---|---|
| [`vax11-cc`](../src/vax11-cc/) | the driver — runs the passes, propagates the universe |
| [`vax11-cpp`](../src/vax11-cpp/) | C preprocessor |
| [`vax11-pcc`](../src/vax11-pcc/) | Portable C Compiler (K&R): C → VAX assembly |
| [`vax11-c2`](../src/vax11-c2/) | peephole object-code improver (`-O`) |
| [`vax11-as`](../src/vax11-as/) | assembler → universal a.out object |
| [`vax11-ld`](../src/vax11-ld/) | linker → executable in the era's native format |
| [`vax11-libc`](../src/vax11-libc/) | the one universal C library + `crt0` |

Object inspection and editing:

| tool | what it does |
|---|---|
| [`vax11-nm`](../src/vax11-nm/) | list symbols |
| [`vax11-das`](../src/vax11-das/) | disassemble (the inverse of `as`) |
| [`vax11-objdump`](../src/vax11-objdump/) | headers, sections, disassembly |
| [`vax11-objread`](../src/vax11-objread/) | the on-disk structures, as they are |
| [`vax11-size`](../src/vax11-size/) | segment sizes |
| [`vax11-strings`](../src/vax11-strings/) | printable strings |
| [`vax11-addr2line`](../src/vax11-addr2line/) | address → function / source line |
| [`vax11-strip`](../src/vax11-strip/) | remove the symbol table (and reloc) |
| [`vax11-objcopy`](../src/vax11-objcopy/) | copy/convert between formats |
| [`vax11-objedit`](../src/vax11-objedit/) | edit header fields in place |

Archives, execution, environment:

| tool | what it does |
|---|---|
| [`vax11-ar`](../src/vax11-ar/) | archive builder/reader |
| [`vax11-ranlib`](../src/vax11-ranlib/) | build an archive's symbol directory |
| [`vax11-lorder`](../src/vax11-lorder/) | object dependencies, as pairs |
| [`vax11-tsort`](../src/vax11-tsort/) | topological sort (orders an archive) |
| [`vax11-apsim`](../src/vax11-apsim/) | user-mode VAX UNIX simulator |
| [`vax11-universe`](../src/vax11-universe/) | select the era for the toolchain |

---

## 7. Examples

```sh
# the same source, built and run as three different eras
for u in 32v bsd43 openbsd; do
  vax11-cc -u $u -o hello.$u hello.c && vax11-apsim -u $u ./hello.$u
done

# inspect what the compiler emitted, without a driver
echo 'sq(x) int x; { return x*x; }' | vax11-pcc

# look inside a linked executable
vax11-nm hello.bsd43
vax11-objread -h hello.bsd43        # the a.out header, decoded
vax11-das -p hello.bsd43            # disassemble it

# build a library and use it
vax11-ar r libfoo.a a.o b.o && vax11-ranlib libfoo.a
vax11-ld --universe=bsd43 -o prog crt0.o prog.o -L. -lfoo -lc
```

---

## 8. Going deeper

- [design.md](design.md) — the whole-toolchain design and the two-axis model.
- [libc-universe-design.md](libc-universe-design.md) — the universe mechanism in
  depth (`__univ`, the movers, one library for every era).
- Per-tool docs — `src/<tool>/README.md` and `src/<tool>/docs/`.
- [pcc-lineage.md](pcc-lineage.md), [gcc-bootstrap.md](gcc-bootstrap.md),
  [bootstrap-libc.md](bootstrap-libc.md) — the compiler lineage and bootstrap.
