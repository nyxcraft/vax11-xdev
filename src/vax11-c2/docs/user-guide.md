# vax11-c2 — user guide

`vax11-c2` is Berkeley's `c2`, the C **object-code improver** — a peephole
optimiser that reads VAX assembly and writes tighter VAX assembly. It is the
`-O` pass of `vax11-cc`, run between the compiler and the assembler. It computes
nothing about the target era: its output is the same VAX assembly whatever the
universe (see the [design document](design.md)).

---

## 1. Synopsis

```
vax11-c2 [-i] [-f] [-b] [-r] [infile [outfile]]
```

With no filenames it filters standard input to standard output, which is how
`vax11-cc -O` runs it. With one name it reads that file to stdout; with two, the
first is the input and the second the output.

---

## 2. Options

| option | meaning |
|---|---|
| `-i` | assume a memory operand may be an **I/O-space** address (a device register), so decline transforms that would change how it is touched — for kernel/driver code (`okio`) |
| `-f` | enable the floating-point **`mov` rewrite** (splitting a float move into the narrower integer moves it is equivalent to) |
| `-b` | enable the `bit`→`JBC/JBS` transform (see §3) |
| `-r` | the assembler relaxes `sob`/`aob`: drop c2's distance guard (see §4) |

Unrecognised flags are ignored, so a driver that forwards an option c2 does not
know (for instance a universe setting) does no harm.

---

## 3. `-b` — the `bit` transform, off by default

`c2` can turn `bit $<power of two>,a` plus a following `JEQ`/`JNE` into a single
`JBC`/`JBS`. On a **memory** operand that touches the whole longword containing
the bit, so a bit test on an object at the very end of a page reaches into the
next one — which once trapped the kernel, and CSRG removed the transform in
response. It is therefore **off by default**; `-b` restores it, for code you know
does not sit a bit against a page boundary.

---

## 4. `-r` — the loop-instruction distance guard

The VAX loop instructions `sobgeq`/`sobgtr`/`aoblss`/`aobleq` carry a one-byte
displacement, so their target must be within about 128 bytes. By default c2
declines the loop-instruction rewrite when the target is too far, because
`vax11-as` reports "Branch too far" on an out-of-range one rather than relaxing
it. `-r` tells c2 the assembler *does* relax (tunnels through a jump), so the
guard is dropped and every eligible loop becomes a loop instruction. Use it only
with an assembler that relaxes; `vax11-as` does not.

---

## 5. Exit status

Zero on success. c2 does not fail on the *content* of well-formed assembly — it
either improves a construct or leaves it alone — so a non-zero status means an
I/O problem (a file it could not open).

---

## 6. Examples

```
vax11-c2 < foo.s > foo.opt.s          # the usual filter form (what cc -O runs)
vax11-c2 foo.s foo.opt.s              # named input and output
vax11-c2 -b < k.s > k.opt.s           # allow the bit transform
vax11-c2 -r < foo.s > foo.opt.s       # assembler relaxes: no distance guard
```

Continue to the [design document](design.md) for the passes c2 runs and why its
output is the same for every universe.
