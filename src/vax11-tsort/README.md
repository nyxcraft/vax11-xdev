# vax11-tsort

Topological sort — the companion to [`vax11-lorder`](../vax11-lorder/). It reads
pairs describing a partial order and prints the items in a consistent total
order, so an archive's members can be laid out for a linker that makes a single
pass.

    vax11-tsort [file]

Input is whitespace-separated tokens read in pairs. A pair `a b` is an edge (`a`
before `b`); a pair `a a` merely registers a node, so an item with no
dependencies still appears — the convention `lorder` uses. Output is one item per
line, in an order where every node precedes the nodes that depend on it, with
insertion order breaking ties so the result is deterministic.

**A cycle is reported, not fatal.** A real library has mutually dependent
objects, so `tsort` names the cycle on stderr and breaks it, still printing a
usable order and exiting 0 — a period build must not stall on the cycles a
`libc` contains.

There is nothing VAX-specific here — it is pure text processing, a faithful,
modernised port of the Version 7 `tsort` the period build scripts were written
against. It is provided so the `vax11-lorder | vax11-tsort` pipeline is
self-contained rather than leaning on the host's `tsort`.

## Documentation

- **[User guide](docs/user-guide.md)** — the input/output convention, cycles, and
  examples.
- **[Design](docs/design.md)** — the V7 algorithm, the insertion-order sweep, the
  cycle-breaking, and the testing.

## Build and test

    make          # builds ../../bin/vax11-tsort
    make check    # 9 checks: the order property, self-pairs, cycles, determinism,
                  # and the real lorder | tsort pipeline end to end

`vax11-lorder` — which reads the VAX objects to produce the pairs — is documented
in [its own directory](../vax11-lorder/).
