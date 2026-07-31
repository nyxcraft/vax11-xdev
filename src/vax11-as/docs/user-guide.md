# vax11-as — user guide

`vax11-as` is the VAX-11 assembler — Berkeley's 4.1BSD-lineage `as`, carried
forward as a host cross-assembler with the full VAX instruction set and bit-exact
softfloat. It reads VAX assembly and writes a VAX a.out (or ELF32-VAX) object. It
runs on your host and targets the VAX.

For how it works inside — the two passes, the era-format model — see the
[design document](design.md).

---

## 1. Synopsis

```
vax11-as [-o outfile] [--std=ERA | --universe=ERA | -u ERA] [-melf]
         [-J] [-R] [-L] [-W] [-V] [-a n] [-d 1|2|4] [-M octal]
         [-C] [--stats] [-t dir] file ...
```

With no `-o`, the object is written to `a.out`. Multiple input files are
assembled as one translation unit, in order.

---

## 2. Options

| option | meaning |
|---|---|
| `-o outfile` | write the object to `outfile` (default `a.out`) |
| `--std=ERA` | emit that era's exact object format (see §3) |
| `--universe=ERA` / `-u ERA` | the same, spelled as the rest of the toolchain does |
| `-melf` / `-melf32-vax` | write the object as **ELF32-VAX** instead of a.out |
| `-J` | assemble `jbr`/`jxx` as jumps, not span-relaxed branches |
| `-R` | place initialised `.data` in read-only text |
| `-L` | keep local (`L`-prefixed) labels in the symbol table |
| `-W` | silent: suppress warnings |
| `-V` | use a temporary file for the interpass stream, not core |
| `-a n` | cap `.align` to 2ⁿ (as 4.3+ `maxalign`) |
| `-d 1\|2\|4` | bytes to reserve for an as-yet-unseen pointer (default 4) |
| `-M octal` | override the a.out magic number (octal) |
| `-C` | print 3BSD-style assembler statistics |
| `--stats` | extended report: statistics plus the instruction histogram |
| `-t dir` | directory for temporary files |
| `-v` | print the version and exit |

---

## 3. `--std=` — which era's object to produce

The VAX assembler changed in small, byte-visible ways across the releases — the
a.out magic, the data-page rounding, the symbol-table shape, a few
floating-point quirks. `--std=ERA` reproduces the exact bytes a given era's `as`
produced; the default (no `--std`) is the native 4.x format, which is also the
one universal format the toolchain links.

```
vax11-as foo.s -o foo.o                 # the universal object (default)
vax11-as --std=32v foo.s -o foo.o       # exactly what 32V's as would emit
vax11-as --std=4.2 foo.s -o foo.o       # 4.2BSD's object bytes
```

The era name is resolved through the toolchain's shared universe table, so every
spelling the other tools accept works here too — canonical (`32v`, `bsd42`,
`bsd43tahoe`, `bsd44lite2`, `ultrix`) and period/historical (`v7`, `4.2`,
`tahoe`, `ucb`, `reno`, `lite2`, `ult`). `vax11-universe --list` shows them.

**A note on the environment.** Unlike `vax11-ld`, `vax11-cpp` and `vax11-apsim`,
`as` does **not** read `$VAX11_UNIVERSE` to choose the format — that variable is
the shared *runtime* era, and the object format has to stay universal so ordinary
compiles link against the one `vax11-libc`. The era format is chosen only
explicitly, with `--std` (or `--universe`/`-u`) on the command line. See the
[design document](design.md) for why the two are kept apart.

---

## 4. Output format

Native output is VAX a.out. `-melf` rewrites the finished object as ELF32-VAX,
which is what the modern (NetBSD/OpenBSD) targets read.

---

## 5. Exit status

Zero on a clean assembly; non-zero if any statement fails to assemble (a bad
mnemonic, an undefined symbol used where a value is required, an unknown option
or `--std`). Diagnostics name the file and line.

---

## 6. Examples

```
vax11-as start.s -o start.o                    # assemble to start.o
vax11-as --std=3bsd libc_pieces.s -o p.o       # 3BSD-exact object bytes
vax11-as -melf mod.s -o mod.o                  # ELF32-VAX output
vax11-as -J -R crt0.s -o crt0.o                # jumps, read-only data
```

Continue to the [design document](design.md) for the two passes, the a.out
writer, and how the era-format gates were measured.
