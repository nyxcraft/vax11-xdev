# vax11-xdev — design

This is the design of the whole toolchain: what it is, the one idea that shapes
all of it, and how the two dozen tools fit into a single coherent system. For how
to *use* it, see the [user guide](user-guide.md). Each tool has its own
`src/<tool>/docs/design.md` for the depth this document only points at.

---

## 1. What this is

`vax11-xdev` is a **host-side, multi-universe VAX-11 cross-development toolchain**.
On a modern LP64 Linux host it does two things a period VAX could do only for its
own release:

- **Build** VAX programs — preprocess, compile, optimize, assemble, link — into
  real VAX objects and executables; and
- **Run** them, unmodified, under a user-mode VAX UNIX simulator.

And it does both **faithfully across every VAX UNIX era** — System III and V,
32V, 3BSD, 4.0 through 4.4 BSD (with Tahoe, Reno, Net/1, Net/2), the Research
Eighth–Tenth Editions, Ultrix, and NetBSD/OpenBSD — from **one** set of tools and
**one** C library. No host floating point is used anywhere; VAX F/D/G/H arithmetic
is bit-exact softfloat.

The pieces are a full compiler chain (`cpp` → `pcc` → `c2` → `as` → `ld`, driven
by `cc`), a matching binutils family (`nm`, `ar`, `ranlib`, `strip`, `size`,
`objdump`, `objcopy`, `objread`, `objedit`, `addr2line`, `strings`, `lorder`,
`tsort`), the one universal C library (`libc`), the simulator (`apsim`), and the
environment selector (`universe`).

---

## 2. The one idea: two axes of "which UNIX"

Everything here is organized around a single distinction that period toolchains
conflated. "Which UNIX" is really **two independent questions**, and the toolchain
keeps them apart:

- **The runtime era** — *which kernel ABI the program runs against.* Selected with
  `--universe=ERA` (or `-u`, or the `VAX11_UNIVERSE` that `vax11-universe`
  exports). It decides the syscall numbers/shapes a program makes, the era its
  `#ifdef`s see, and the native format its executable is written in.
- **The object format** — *what rounding the intermediate objects carry.* Selected
  with `--std=ERA`. It is a property of the `.o` files, not of the era they run
  in.

The payoff of separating them is that **the intermediate objects and the C library
are ONE universal format**, so everything links together regardless of target era;
only the *final executable* is converted to the target's native shape. The
mechanism has three coordinated halves:

1. **`vax11-ld` stamps `__univ`.** `--universe=ERA` synthesizes an absolute symbol
   `__univ` equal to that era's id, and converts the executable to the era's native
   a.out (OMAGIC/NMAGIC/ZMAGIC, its data page and symbol shape) — or ELF for the
   ELF eras. See [`libc-universe-design.md`](libc-universe-design.md).
2. **The one `vax11-libc` dispatches on `__univ`.** There is a single `libc.a`;
   `crt0` copies the stamped `__univ` into a C cell, and the handful of routines
   whose kernel ABI moved (`fork`, `wait`, `setjmp`/`longjmp`, `signal`, `creat`,
   the renumbered stat calls) branch on it at run time — a runtime `if` on a
   link-time constant. One library serves every era.
3. **`vax11-apsim` matches the personality.** The simulator selects the same era's
   syscall table and structure shapes from `VAX11_UNIVERSE`, so what the linker
   stamped, the library dispatches, and the kernel provides all agree.

The names live in **one table**, `src/common/universes.tsv` (compiled to
`universe.h`); `ld`, `apsim`, and `universe` resolve through it, so a universe name
means the same thing everywhere. Adding a universe is adding a row.

---

## 3. One ISA, three consumers

The assembler, the disassembler, and the simulator must agree, to the operand, on
every VAX instruction — or code that assembles will disassemble wrong or execute
wrong. They agree because they read **one source of truth** in `src/common`:

- **`instrs` / `instrs.esc`** — the opcode and operand-signature tables (each
  instruction's operand count, access class, and data type), and the G/H-float
  escapes;
- **`vaxisa.h`** — the shared operand model built from those tables, used by `das`
  and `apsim`;
- **`vaxfp.h`** — bit-exact VAX F/D/G/H softfloat, used by `as` (constant folding)
  and `apsim` (execution), so no result depends on the host's FPU.

`as` encodes against these tables, `das` decodes against them, and `apsim`
executes against them. A discrepancy is impossible to introduce in one without the
others noticing — which is exactly why the ISA lives in one place.

---

## 4. The pipeline and the object model

A compile is the classic Berkeley pipeline, each stage a separate host tool:

```
cpp  →  pcc (ccom)  →  c2  →  as  →  ld            run:  apsim
```

`vax11-cc` is the driver: it compiles nothing itself, it runs the passes in order
and propagates the universe to each through the environment. The stages:

- **`cpp`** — John Reiser's 1978 preprocessor; also where an era's `#ifdef`s are
  dated.
- **`pcc`** — the 1990 Berkeley Portable C Compiler (K&R); C → VAX assembly. It
  emits no era-specific code — the VAX C ABI is stable — so its output is universal.
- **`c2`** — the peephole object-code improver (optional, `-O`).
- **`as`** — the 4.1BSD-lineage assembler; writes a universal a.out object.
- **`ld`** — resolves, lays out, relocates, and writes the executable in the
  target era's native format.

The **object formats** are read through shared decoders so every tool agrees on
them: `src/common/vaxobj.h` handles both a.out flavours — the 4.0BSD+ 12-byte
nlist with a string table (`VO_AOUT_BSD`) and the System III / V7 16-byte
inline-name nlist (`VO_AOUT_SYS3`) — plus ELF32-VAX, and the MID-tagged
NetBSD/OpenBSD a.out; `src/common/vaxar.h` handles the archive formats. The
binutils family (`nm`, `strip`, `size`, `objdump`, `objcopy`, `objread`,
`objedit`, `addr2line`, `strings`) are thin front ends over those decoders, which
is why they all handle every personality uniformly.

---

## 5. The tools, by role

| role | tools |
|---|---|
| **compiler chain** | `cc` (driver), `cpp`, `pcc`, `c2`, `as`, `ld` |
| **C library** | `libc` (one universal `libc.a` + `crt0`) |
| **object inspection** | `nm`, `objdump`, `objread`, `size`, `strings`, `addr2line`, `das` |
| **object editing** | `strip`, `objcopy`, `objedit` |
| **archives** | `ar`, `ranlib`, `lorder`, `tsort` |
| **execution** | `apsim` (user-mode VAX UNIX simulator) |
| **environment** | `universe` (selects the era for the whole toolchain) |

Each has a `README.md` and `docs/{design,user-guide}.md` under `src/<tool>/`.

---

## 6. Faithfulness is the correctness standard

The tools are not "close enough." Two rules run through the whole project:

- **Run it, don't inspect it.** A tool that produces plausible bytes and faults is
  the failure mode that matters, so the decisive test is almost never that a file
  looks right — it is that `apsim` *runs* the program and it prints (or exits) what
  the source says. The compiler suite, the linker suite, and the libc suite all
  end in execution; the assembler and pcc additionally hold byte-exact golden
  output.
- **Reproduce the era, bug and all.** Where a release shipped a real behavior —
  including a real bug — the toolchain reproduces it under that universe rather
  than "fixing" it. The worked example is 32V's `longjmp`, which returned garbage;
  under `--universe=32v` it still does, and the suite asserts it. A bug that was
  part of an era's ABI is part of what faithful means.

Where possible, output is measured against ground truth: `ld`'s native formats
against each era's real `/bin` and `a.out.h`; the compiler against real 1979–1990
libc source from more than a dozen era trees.

---

## 7. Shared infrastructure

`src/common` is the single source of truth the whole toolchain is built on, and
the reason a change stays consistent across two dozen tools:

- `universes.tsv` → `universe.h` — the universe table (ids, aliases, apsim
  personality flags, page rounding), via `mkuniverse.py`;
- `vaxobj.h`, `vaxar.h` — the object and archive decoders;
- `instrs`, `instrs.esc`, `vaxisa.h`, `vaxfp.h` — the ISA and softfloat;
- `config.mk` — the shared build flags that let vintage K&R C build on a modern
  host.

The syscall number table (`src/vax11-apsim/docs/syscalls/numbers.tsv`) is shared
between `apsim` (which implements the calls) and `libc` (whose pure stubs are
*generated* from it), so a number is defined once.

---

## 8. Bootstrap and self-host

The toolchain's ultimate test is that it can build each era's **own** tools. The
cross tools compile and link a target release's native `as`, `cpp`, `pcc`, and
ultimately gcc's `cc1`, against a faithful per-era libc, and run them under the
matching `apsim` personality — iterating to a self-hosting fixed point where the
target compiler reproduces its own output. The pcc chain reaches through
4.3BSD-Reno; Net/2 and 4.4 and the modern BSDs are gcc's, bootstrapped the same
way. See [`bootstrap-libc.md`](bootstrap-libc.md),
[`bootstrap-sys3.md`](bootstrap-sys3.md), [`gcc-bootstrap.md`](gcc-bootstrap.md),
and [`pcc-lineage.md`](pcc-lineage.md).

---

## 9. Testing

`make check` runs every tool's suite plus the deterministic `apsim` probe suite;
`make check-san` re-runs the simulator under ASan/UBSan. The character of the
suites:

- **run-and-check** — compile/assemble/link, then execute under `apsim` and check
  the answer (the compiler, linker, and libc suites);
- **byte-exact golden** — the assembler's output compared to committed references,
  and pcc's corpus compared instruction-for-instruction;
- **universe sweeps** — the same object or library exercised under the full span of
  universes, which is what proves the two-axis model actually holds (the libc's
  `check-all` runs the suite under all 23 personalities from one build).
