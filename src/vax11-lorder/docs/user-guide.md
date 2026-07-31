# vax11-lorder — user guide

`vax11-lorder` lists the dependencies among a set of VAX object files as pairs
for `tsort(1)`, so an archive's members can be ordered for a linker that makes a
single sequential pass. It reads both a.out flavours and ELF32-VAX, and every
archive personality, directly — no `nm`/`sed`/`sort`/`join` pipeline. It runs on
your host.

For *why* member order matters to the period linkers, and how a definition is
decided, see the [design document](design.md).

---

## 1. Synopsis

```
vax11-lorder file ... | tsort
```

Each `file` is an object or an archive. The output is pairs on stdout; pipe them
through `tsort` to get a linkable order.

---

## 2. What it prints

Two kinds of line:

- **`file file`** — every input is first paired with itself, so an object that
  neither defines nor references anything still survives `tsort` and reaches the
  archive.
- **`a b`** — object `a` references a symbol that object `b` **defines**; in a
  one-pass link, `a` must come before `b` so the reference is still open when the
  linker reaches `b`.

For an archive, each member is a node named `archive(member)`.

```
$ vax11-lorder a.o b.o c.o | tsort
a.o        # a.o calls b.o calls c.o
b.o
c.o
```

---

## 3. What counts as a definition

A **definition** is a global symbol that satisfies a reference:

- **a.out** — a global in **text (T)** or **data (D)**, exactly the letters the
  BSD and System III `lorder` matched;
- **ELF** — those, plus a global in **read-only data (R)** or **small data (G)**,
  as NetBSD's `lorder` matches.

A **reference** is an undefined global (**U**). A **common** symbol (**C**) is
tentative storage the linker merges, *not* a definition — it creates no edge.

---

## 4. Why it exists

A linker with a symbol index does not care what order an archive's members are
in — `vax11-ld` reads `__.SYMDEF`, and re-sweeps when there is none. **The period
linkers do care**: System III's `ld`, and the V7 and 32V ones, make **one
sequential pass** and pull a member only if something is still undefined when
they reach it. Their old 16-bit archives have nowhere to put an index, so *the
order of the members is the dependency information*. Getting it wrong does not
fail at archive time; it fails at link time with symbols undefined that are
plainly present in the library. So `lorder | tsort` is how an archive is built to
be consumed by a period linker running under `vax11-apsim` — it is what the
original build scripts (System III's `libc.rc`) call by name.

`tsort` has nothing VAX-specific about it — it is pure text processing — but it
is provided as [`vax11-tsort`](../../vax11-tsort/) so the pipeline is self-contained
rather than leaning on the host's. `lorder` is the half that has to read VAX
objects.

---

## 5. Exit status

- **0** — success.
- **non-zero** — a file could not be read, was not a VAX object, or an archive
  was malformed (the pairs for the readable inputs are still printed).

---

## 6. Examples

```
vax11-lorder *.o | tsort                    # a linkable member order
vax11-ar cr libc.a `vax11-lorder *.o | tsort`   # build an ordered archive
vax11-lorder libc.a                          # dependencies among an archive's members
```

Continue to the [design document](design.md) for the definition rule and the
graph construction.
