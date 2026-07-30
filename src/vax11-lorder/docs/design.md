# vax11-lorder — design

This document explains what `lorder` computes, which symbols count as
definitions, and why it reads objects itself instead of driving `nm`. For how to
*use* it, see the [user guide](user-guide.md).

The tool is one file, `lorder.c`, over the shared `../../common/vaxobj.h` reader
and `../../common/vaxar.h` archive model.

---

## 1. The graph, and why it is for a one-pass linker

`lorder` builds the reference→definition graph over a set of objects and prints
its edges for `tsort`. The point is the **period linkers**: System III's `ld` and
the V7/32V ones make a single sequential pass over an archive and pull a member
only if something is undefined by the time they reach it. Those archives (the old
16-bit `0177545` format) carry no symbol index, so the *order* of the members is
the only dependency information there is. An archive in the wrong order links with
symbols undefined that are plainly present in it — a failure at link time, not at
archive time, which is why getting the order right up front matters.

So for each object `lorder` prints `label label` first — so an isolated object
still reaches `tsort` — and then, for every symbol, an edge from each object that
**references** it to each object that **defines** it.

---

## 2. What is a definition

The classification is the whole correctness content of the tool, and it is
per-format, matching what each era's `lorder` matched:

- **a.out** — a global **text (T)** or **data (D)** symbol is a definition; this
  is exactly the `[TD]` every BSD `lorder` from 2.9BSD through 4.4BSD matched, and
  it is right for a.out objects, whose global definitions are functions (T) and
  initialised data (D).
- **ELF** — those, plus a global in **read-only data (R)** or **small data (G)** —
  the `[TDGR]` NetBSD's `lorder` matches. An ELF object can define a global `const`
  in `.rodata`; missing it would drop a real dependency. (This toolchain's own ELF
  output, built from the a.out text/data/bss model, never has a `.rodata` section,
  so an R definition comes only from a foreign ELF object — which is why the test
  synthesises one.)

A **reference** is an undefined global (**U**), in either format. A **common**
symbol (**C**) is *not* a definition: it is tentative storage the linker merges,
and counting it would invent edges between objects that merely share a `.comm`.
The type letter comes from the same `vo_typechar`/`vo_typechar_elf_sec` the rest
of the toolchain uses, so `lorder`'s idea of a definition is `nm`'s.

---

## 3. Reading objects, not driving nm

The historical `lorder` is a shell pipeline — `nm` piped through `sed`, `sort`,
and `join` — and this toolchain shipped a faithful port of 4.4BSD's for a while.
`lorder.c` replaces it: it reads the symbol tables itself through `vaxobj.h`,
which normalises System III, BSD/Ultrix, and ELF32-VAX. That removes the
dependency chain and, more importantly, stops making `nm`'s *display format* an
interface between two programs. It walks archives the way `vax11-nm` does —
recognising `!<arch>`, the old `0177545`, and `<ar>`, resolving BSD `#1/` long
names, and skipping the symbol directory — and treats each member as its own
graph node. The suite runs it with every helper hidden from `PATH` to prove it
needs none.

---

## 4. Testing

`make check` (8 checks) builds a small graph — `a` calls `b` calls `c`, `d` alone
— and asserts the **property** the pairs must have rather than their exact text:
after `tsort`, every caller sorts before what it calls, and the isolated object
still appears. A single argument is named twice; a `.comm` symbol creates no edge;
a System III (16-byte inline-name) object still yields its edge; archive members
relate independently; and the whole thing runs with `PATH` emptied. The ELF
read-only-data rule is checked with a hand-made ELF32-VAX pair — `def.o` defining
a global in a read-only section (which `nm` reads as R) and `ref.o` referencing
it — where the edge appears only because R is now counted.

Beyond the suite, the audit cross-checked `lorder`'s edges against an
`nm`-derived def/ref set on six real `libc.a` archives spanning 32V–V10; they
matched exactly.

---

## 5. For a maintainer

- **The definition letters are the contract.** a.out is `[TD]`, ELF adds `[RG]`,
  `U` is a reference, `C` is neither. If you change the set, change it against the
  reference `lorder` for that universe (BSD's `[TD]`, NetBSD's `[TDGR]`).
- **Classification goes through `vo_typechar`** so it cannot drift from `nm`; do
  not read symbols any other way.
- **Every object is self-paired** so `tsort` never drops a node; keep that.
- **`tsort` is target-independent** (pure text processing) but is provided as
  `vax11-tsort` so the pipeline is self-contained; keep the two separable.
