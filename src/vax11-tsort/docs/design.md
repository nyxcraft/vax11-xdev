# vax11-tsort — design

This document describes the algorithm `tsort` uses, how it handles cycles, and
why it exists in a VAX toolchain at all when it contains no VAX-specific code.
For how to *use* it, see the [user guide](user-guide.md).

The tool is one file, `tsort.c`, with no shared dependencies — it is pure text
processing.

---

## 1. Why it is here

A linker with a symbol index does not care about archive member order, but the
**period linkers** (System III's `ld`, and the V7/32V ones) make a single
sequential pass and pull a member only if something is undefined when they reach
it — so the *order* of the members is the dependency information. `vax11-lorder`
reads the objects and emits the dependency pairs; `tsort` turns those pairs into
an order. `lorder` is the half that has to understand VAX objects; `tsort` is the
half that does not. It is provided here only so the pipeline is self-contained
and a build under `vax11-apsim` does not have to reach for the host's `tsort`.

Because there is nothing target-specific about it, this is a faithful, modernised
port of the **Version 7 `tsort`** (Spencer and McIlroy) rather than a fresh
design — the same algorithm the period build scripts were written against.

---

## 2. The model

Each token becomes a node, kept on an **insertion-order chain** so the output is
deterministic. A pair `a b` records `a` as a *predecessor* of `b` (an edge that
says `a` comes first); a pair `a a`, or a duplicate edge, records nothing new but
still ensures the node exists. Predecessors are stored on the *successor*, which
is what the sweep needs to ask "may this node be emitted yet?".

Node lookup and the sweep are linear scans, as in V7 — an archive has a few
hundred members and a few thousand edges, well within reach; there is no need for
a hash table. The one modernisation to the data handling is the token reader,
which grows to fit so a long label like `libc.a(some_long_member.o)` is read
whole rather than truncated at the fixed width V7 used.

---

## 3. The sweep, and breaking a cycle

Output is produced by repeated sweeps. On each sweep, `tsort` finds the first
node (in insertion order) that is still live and has **no live predecessor** —
everything it depends on has already been emitted — prints it, and marks it dead.
When a sweep finds live nodes but *every* one still has a live predecessor, the
remaining graph is a cycle.

A partial order has no cycles, but real inputs do (a library's objects call one
another in loops), and stopping would be useless. So `findloop()` — ported from
V7 — walks the predecessor chain twice: once marking the nodes it passes, and a
second time over just the nodes on the cycle, naming each on standard error. It
returns one of them, which the sweep emits to break the deadlock; the rest go
back to live and the sweep continues. A usable order comes out, and the exit
status stays **0** — a cycle is reported, not treated as a fatal error, because a
period build must not stall on the cycles a real `libc` contains. (Some later
`tsort`s exit non-zero here; the V7 behaviour is the one the period scripts
expect.)

---

## 4. Testing

`make check` (9 checks) asserts the **property** the output must have rather than
its exact text, since a topological order is not unique: every edge `a b` places
`a` before `b`; a self-paired node survives; every node appears exactly once; the
output is deterministic; a file argument reads like stdin; and a cycle is named
on stderr with all nodes still printed and exit 0. Two checks tie it to its
purpose: the output is confirmed to be a valid order where the host `tsort`'s is,
and the real `vax11-lorder | vax11-tsort` pipeline is run end to end and every
caller confirmed to sort before its callee. An odd number of input tokens is
rejected.

Beyond the suite, `lorder | tsort` was run on a real `libc.a`: all 161 members
appear and all 234 dependency edges are respected.

---

## 5. For a maintainer

- **It is target-independent** — keep it so. Nothing here should learn about VAX
  objects; that is `lorder`'s job.
- **Insertion order is the tie-break** — it is what makes the output
  deterministic and matches V7; do not reorder the node chain.
- **A cycle is a warning, not a failure.** Report it and keep producing output;
  a period `libc` build depends on that.
