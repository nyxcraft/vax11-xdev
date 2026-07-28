# vax11-xdev

Host-side, multi-version **VAX-11 cross-development tools**, split off from the
`~/vax*-toolchain` repos as the best standalone version of each:

| Tool             | What it is                                                        |
|------------------|-------------------------------------------------------------------|
| **`vax11-as`**   | Universal full-ISA VAX-11 assembler (4.1BSD base + `--std` presets)|
| **`vax11-das`**  | Full-binary VAX-11 disassembler (reads `a.out` 0407/0410/0413)     |
| **`vax11-apsim`**| User-mode VAX-11 Unix simulator (runs genuine 4.1BSD VAX `a.out`)  |
| **`vax11-universe`** | Select a coordinated toolchain and apsim personality environment |

All three run on a modern LP64 Linux host. They share a single **VAX ISA source
of truth** — the assembler's own `instrs` / `instrs.esc` operand-signature
tables — so `as` codegen, `das` decode, and `apsim` execution all agree on every
instruction's operand count, access class, and data type. VAX floating point is
bit-exact softfloat (no host FP) via `vaxfp.h`.

## Layout

```
src/
  common/        shared, single source of truth (headers + tables only)
    instrs, instrs.esc   VAX opcode / operand-signature tables
    vaxisa.h             shared operand model (used by das + apsim)
    vaxfp.h              bit-exact VAX F/D/G/H softfloat (used by as + apsim)
    vaxatof.h, vaxatof41.h   era-faithful atof reproductions (used by as)
    a.out.h, pagsiz.h        VAX on-disk format / page constants
    config.mk            shared build flags
  vax11-as/      the assembler (9 .c + headers)
  vax11-das/     the disassembler (das.c)
  vax11-apsim/   the simulator (apsim.c + apsim_exec.h + README)
bin/             built tool binaries (git-ignored)
```

Include model (collapses the toolchains' `-Ias -Icross -Ivaxisa` onto one dir):
`as` builds with `-I. -I../common`; `das`/`apsim` with `-I../common` (das also
uses the host's `<ar.h>`).

## Build

```sh
make            # builds bin/vax11-as, bin/vax11-das, bin/vax11-apsim
make clean
```

Requires a C compiler as `cc` (gcc/clang). The sources are pre-ANSI (K&R) C;
`src/common/config.mk` supplies the `-std=gnu89 -fcommon …` flags that let them
build cleanly on a modern host (see NOTES.md).

## Use

```sh
# assemble
bin/vax11-as -o prog.o prog.s
bin/vax11-as -v                       # version / supported extensions

# disassemble an a.out object or executable
bin/vax11-das prog.o
bin/vax11-das -a a.out                # -a = show addresses, -p = raw

# run a genuine 4.1BSD VAX binary
bin/vax11-apsim /path/to/vax/basename /usr/src/foo.c .c
echo 'hello vax' | bin/vax11-apsim /path/to/vax/rev
bin/vax11-apsim -s prog               # -s trace syscalls, -t trace instructions
```

`apsim` honors `APSIM_ROOT` (guest filesystem root), `APSIM_ENV` (guest env),
and debugging aids `APSIM_DBG` / `APSIM_WATCH` / `APSIM_DET` / `APSIM_EPOCH`
(see `src/vax11-apsim/README.md`).

## Provenance

See [NOTES.md](NOTES.md) for exactly which version of each tool was selected and
why. Sources are BSD-licensed (see LICENSE); the vintage Unix content the tools
operate on is under the Caldera ancient-Unix license.
