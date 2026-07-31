# vax11-c2 — design

This document explains what `vax11-c2` is, the peephole passes it runs, the two
era-flavoured knobs it carries, and — the reason a *universe* audit of it is
short — why its output is era-neutral. For how to *use* it, see the
[user guide](user-guide.md).

The sources are `c20.c` (the driver: read the assembly in, iterate, write it
out), `c21.c` (the improver proper — the transformations, and the register
tracking that makes them safe), `c22.c` (the branch-reversal table and the
opcode table), and `instrs.c2` (the instructions c2 recognises).

---

## 1. What it is

`vax11-c2` is Berkeley's **`c2`**, the C object-code improver — `c20.c` SCCS
**4.12**, `c21.c` **4.35**, `c22.c` **4.3**, the CSRG-final (Quasijarus-line)
version. It is the compiler's optional peephole optimiser: `vax11-cc` runs it as
the `-O` pass, between the compiler and the assembler —

```
cpp → ccom (vax11-pcc) → c2 → as → ld
```

— reading the assembly `ccom` produced and writing tighter assembly. It is not a
code generator: it only rewrites what is already there, which is why the only
thing worth asserting about it is that the code still **computes the same
answer** (the test suite runs the optimised program and compares).

---

## 2. How it runs

`c20.c` reads the assembly into an internal list of instructions, then iterates
the improver over it until a pass makes no further change (or the iteration cap
is hit), and writes the result out. The transformations live in `c21.c`:

- **register movement** (`rmove`/`bmove`) — track what each register holds and
  delete a load that reloads a value already there, or move an operation onto a
  register when that lets a later instruction drop;
- **branch and jump tidying** (`jumpsw`, the `revbr` reversal table in `c22.c`)
  — invert a test to fall through, thread a jump that lands on another jump,
  drop a branch to the next instruction;
- **loop instructions** (`addsob`) — turn a counted `cmp`/increment/branch into
  the VAX's own `aoblss`/`aobleq`/`sobgtr`/`sobgeq`, the single-instruction
  add-one-and-branch — the headline win of this version;
- **register-use tracking** (`clearuse`/`clearreg`/`check`) — the bookkeeping
  that keeps every rewrite honest, so a value still live is never clobbered.

---

## 3. Two era-flavoured knobs

Only two behaviours in c2 have anything to do with which BSD it is, and both are
about **safety and the assembler**, not the object it will become:

- **`bitflag` (`-b`) — the `bit`→`JBC/JBS` transform.** `bitopt` turns
  `bit $<power of two>,a` plus a `JEQ`/`JNE` into a single `JBC`/`JBS`. On a
  memory operand those touch the whole longword containing the bit, so a bit
  test on an object at the end of a page reaches into the next one — and CSRG
  switched the whole transform off in `c21.c` 4.25 (sklower, 1992) after exactly
  that trapped the kernel. Quasijarus branched *before* that delta and still had
  it live. It is **off by default** here on CSRG's reasoning — a considered
  response to an observed fault, and this compiler assembles kernel sources —
  with `-b` to restore it for code known to be safe.

- **`relaxflag` (`-r`) — the loop-instruction distance guard.** `sob`/`aob`
  carry a *byte* displacement, so their target must be within ~128 bytes. This
  version of c2 (delta 4.34) emits them regardless, because it was written
  against Quasijarus's `as`, which had just learned to relax an out-of-range one
  by tunnelling through a nearby jump. **`vax11-as` does not do that** — it says
  "Branch too far" and stops. So CSRG's pre-Quasijarus guard is reinstated:
  decline the transform when the target is more than eight instructions away
  (a conservative instruction count, not a byte count). Measured on 108 files of
  4.3BSD libc, the guard is what lets all 108 assemble — without it, `crypt`,
  `ndbm` and `doscan` fail — while still emitting 25 of the 28 loop instructions.
  `-r` says the assembler relaxes and turns the guard off.

Neither knob is selected by the universe (see §4).

---

## 4. The universe audit: c2 is era-neutral

Every other pass answers to a **universe** — cpp to a source era, as to an
object format, ld to the runtime era and the native executable format. **c2 does
not, and correctly so.** It rewrites VAX assembly into VAX assembly using only
base-ISA instructions (`aoblss`, `sobgeq`, `jbr`, the moves and tests) that exist
on every VAX from the 780 onward and in every era. Its output carries no magic,
no symbol format, no `__univ`; those belong to `as` (`--std`) and `ld` (the
`__univ` stamp and the native format) *downstream* of c2. So the very same
optimised assembly, assembled and linked and run for 32V or System III or 4.3BSD
alike, computes the same answer — which the suite checks by running one
c2-optimised loop under a spread of universes and requiring the identical result.

Consistent with that, c2 **reads no `$VAX11_UNIVERSE`** and needs no
`--universe`: when `vax11-cc` exports the universe to its children, c2 simply
ignores it (an unrecognised flag is a no-op, and it consults no environment),
which is the right thing for a pass whose output does not depend on the era. The
two knobs above are the only era-flavoured behaviour, and they track a *safety*
decision and *what `vax11-as` can assemble* — not the target universe. Adding a
universe axis to c2 would be inventing a distinction the tool does not have.

The one genuinely era-adjacent limitation lives next door, not here:
`vax11-as` does not relax an out-of-range `sob`/`aob` the way Quasijarus's
assembler did, which is *why* c2 keeps the distance guard. Teaching the
assembler that relaxation (an `as` change) would let c2 drop the guard and emit
the last few loop instructions; until then the guard is the correct, measured
response.

---

## 5. Testing

`make check` (12 checks). The core seven compile a C function with `vax11-pcc`,
run it through c2, assemble, link and **execute** it under `vax11-apsim`, and
require the c2 build to give the *same answer* as the build without c2 — an
optimiser that deleted the program would fail, where a "did it get shorter" check
would pass. On top of that: `aob` pins that a counted loop really does become a
loop instruction; `bitopt` pins the off-by-default decision and that `-b`
restores it; `sobguard`/`sobasm` pin that a far target declines the transform,
that `-r` re-enables it, and that the guarded output assembles; and `universe`
pins the era-neutrality of §4.

---

## 6. For a maintainer

- **It only rewrites; it never invents an instruction the input didn't imply.**
  Correctness is "same answer", proven by running it, not by inspecting it.
- **`bitopt` stays off by default.** It is a fault response, not a missing
  feature; `-b` is the escape hatch.
- **The distance guard stays until `vax11-as` relaxes `sob`/`aob`.** It is
  measured against real libc; `-r` is for an assembler that tunnels.
- **Do not give c2 a universe axis.** Its output is era-neutral by construction;
  the era is `as`'s and `ld`'s downstream.
