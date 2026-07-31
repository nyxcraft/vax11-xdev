# vax11-tsort — user guide

`vax11-tsort` reads pairs of tokens describing a partial order and prints the
tokens in a total order consistent with it — a topological sort. It is the
companion to [`vax11-lorder`](../../vax11-lorder/): `lorder` produces the pairs, and
`tsort` orders them, so an archive's members can be laid out for a linker that
makes a single pass.

There is nothing VAX-specific about it. It is provided so the `vax11-lorder |
vax11-tsort` pipeline is self-contained rather than depending on the host's
`tsort`.

---

## 1. Synopsis

```
vax11-tsort [file]
```

Reads the pairs from `file`, or from standard input if none is given (or if the
argument is `-`). Writes the ordered items to standard output, one per line.

---

## 2. Input and output

The input is a sequence of whitespace-separated tokens read in pairs. Each pair
`a b` is a **directed edge**: `a` must come before `b`. A pair of the **same
token** (`a a`) is *not* an edge — it merely registers `a` as a node, so an item
that takes part in no ordering still appears in the output. (That is exactly the
convention `lorder` uses for an object with no dependencies.)

```
$ printf 'a b\nb c\nd d\n' | vax11-tsort
a
b
c
d
```

`a` precedes `b` precedes `c`; `d` depends on nothing and no one depends on it,
so it simply appears. Where the order between two items is unconstrained, they
come out in the order they were first seen — so the same input always gives the
same output.

---

## 3. Cycles

A partial order cannot contain a cycle, but real inputs do — a C library has
mutually dependent objects. `tsort` does not stop: it **names the cycle on
standard error** and then breaks it, so a usable order is still printed and a
build does not stall.

```
$ printf 'a b\nb a\n' | vax11-tsort
vax11-tsort: cycle in data:
vax11-tsort:   a
vax11-tsort:   b
a
b
```

The exit status is **0** even so — a cycle is a warning, not a failure, because
the whole point is to keep producing an order the linker can use. (This follows
the Version 7 `tsort`; some later `tsort`s exit non-zero on a cycle.)

---

## 4. Exit status

- **0** — success (including when a cycle was reported).
- **1** — an unreadable file, or an odd number of input tokens.
- **2** — a usage error.

---

## 5. Examples

```
vax11-lorder *.o | vax11-tsort                 # a linkable member order
vax11-ar cr libc.a `vax11-lorder *.o | vax11-tsort`
vax11-tsort deps.txt                            # order the pairs in a file
```

Continue to the [design document](design.md) for the algorithm and the cycle
handling.
