# vax11-as — design

This document explains what `vax11-as` is, how it turns VAX assembly into an
object file, and the one thing it is unusually strict about: reproducing a given
era's object bytes *exactly*. For how to *use* it, see the
[user guide](user-guide.md).

The sources are `asmain.c` (driver, the two passes, the a.out writer),
`asscan.c` (the lexer / pass-1 tokeniser), `asparse.c` and `aspseudo.c` (the
statement and pseudo-op grammar), `asexpr.c` (expressions), `assyms.c` (the
symbol table), `asjxxx.c` (branch-span resolution), `ascode.c` (operand and
instruction encoding), and `asio.c`. The instruction set lives in the shared
tables `../common/instrs` and `instrs.esc`; VAX floating point is the bit-exact
softfloat in `../common/vaxfp.h`.

---

## 1. What it is

`vax11-as` is Berkeley's VAX assembler — `asmain.c` SCCS **4.8 8/20/80**, the
4.1BSD-lineage `as` — carried forward as a host cross-assembler. It reads VAX
assembly and writes a VAX a.out (or, with `-melf`, an ELF32-VAX) object. It is
the reference-quality assembler for this toolchain: **byte-faithfulness is the
whole point** — the object it emits for a given era is meant to be the same
bytes the period assembler produced, down to the padding and the symbol-table
layout, which is why the test suite decodes the output field by field rather
than diffing text.

Two things were added without changing what it emits: the **full VAX ISA**
(every instruction and addressing mode, G/H floating and the vector unit, from
the shared `instrs` tables) and an **all-softfloat** core (`vaxfp.h`), so the
host's own floating point never leaks into a VAX object.

---

## 2. How it runs: two passes and a span-resolver

`main()` runs a fixed pipeline:

1. **argprocess** — the flags, including the `--std` era presets
   (`setstdformat`).
2. **pass 1** — `asscan` tokenises the source into a compact interpass token
   stream and builds the symbol table; location counters advance so every label
   gets a value.
3. **pass 1.5 — `jxxxfix`** — the branch-span resolver. A `jbr`/`jxx` whose
   target turns out to be in range becomes a 1-byte-displacement branch; one out
   of range becomes a branch-plus-`jmp`. Because that choice changes the size of
   the code between two labels, it has to be settled *before* addresses are
   final — hence its own pass.
4. **pass 2** — re-reads the token stream and emits bytes, now that every
   address is known.

The back half of `asmain.c` lays the object out — `roundsegments`, `build_hdr`,
`fillsegments`, `reloc_syms`, `fix_a_out` — and owns the segment location
counters, the a.out header, and the feature gates §4 describes.

---

## 3. Output: a.out, and ELF by conversion

The native output is VAX a.out. `-melf` (spelled like gas's emulation flag)
rewrites the finished object as **ELF32-VAX** in place — the assembler builds the
a.out and `to_elf` converts it, rather than emitting ELF directly, because the
a.out writer patches its own header afterward and a second format in the hot path
would have to mirror every one of those patches.

---

## 4. `--std=`: reproducing an era's object, byte for byte

This is the substantive part. The VAX `as` changed in small, byte-visible ways
across the releases — the a.out magic, the data-page rounding, the symbol-table
shape, and a handful of floating-point quirks — and `--std=RELEASE` selects the
exact combination a given era produced. The default (no `--std`) is the native
4.x format. Each preset is a **measured** era→gate combination (the "as-variance
study"), set in `setstdformat`; the gates are:

| gate | what it controls |
|---|---|
| `feat_nmagic` | a.out magic `0410` (NMAGIC) vs `0407` (OMAGIC) |
| `feat_symtab_inline` | 16-byte inline-name nlist, no string table (pre-flexnames) |
| `feat_datbase_mask` | data-segment round: 512 (32V/SysIII), 1024 (3BSD), native |
| `feat_float_engine` | `atof.s` (4.x) vs `atofo.s` (pre-4.0) conversion |
| `feat_float_chop` / `feat_float_shortlit_all` / `feat_float_reloc` / `feat_fwdref_float_slot` | pre-4.0 float-immediate handling |
| `feat_float_imm_garbage` | the 3BSD-only non-short-immediate → `0xffffffff` bug |
| `feat_quad_integer` | `.quad` is an 8-byte integer (4.1c+) vs a D-float (4.0/4.1) |
| `feat_fill_dotp` | `.fill` location-counter fix: none (4.0/4.1) / pass-1 (4.1c/4.2) / both (4.3) |
| `feat_new_float_directives` | `.ffloat`/`.dfloat`/`.gfloat`/`.hfloat`/`.octa` recognised (4.1c+) |

The presets group the eras that share a combination: System III and System V.2
are the same Bell codebase as 32V; 4.3-Tahoe/-Reno, Net/1, Net/2 and 4.4BSD are
byte-compatible with 4.3; Ultrix is 4.3-lineage a.out. Adding a supported era is
adding a preset, not a version test scattered through the code.

The era **name** is resolved through the one shared alias table every tool reads
(`../common/universes.tsv` → `universe.h`), so `--std=4.2`, `v7`, `tahoe`, `ucb`,
`reno`, `lite2`, `ult` name the same eras here as they do in `vax11-ld`,
`vax11-cpp` and `vax11-apsim` — the assembler is not the one tool with its own
spelling of the universes.

---

## 5. Where `as` sits in the universe model

The toolchain treats a **universe** as two things (see the cc design doc):

- the **runtime era**, carried by the `__univ` value `vax11-ld` stamps, which is
  also what makes `ld` write the final executable in that era's native format;
- the **object format**, which is `as`'s `--std`.

`as` owns only the object-format axis, and it owns it **explicitly**. It emits
the one *universal* object format by default (OMAGIC, BSD string-table symbols),
because the intermediate objects and the universal `vax11-libc` all have to link
together, and a link cannot mix formats. It therefore **does not read
`$VAX11_UNIVERSE`** for the format — that variable is the shared *runtime* era,
and honouring it here would turn ordinary compiles into unlinkable era-format
objects. Reproducing a specific era's object bytes is the separate, opt-in job of
`--std` (and, since `as` has only this one era axis, `--universe`/`-u` on its own
command line are accepted as spellings of `--std`). Universal by default;
era-exact on request.

---

## 6. Byte-faithfulness and the harness

Because the tool's value is the bytes, a green build proves nothing; the suite
proves the output. `make check` decodes each object with `asdump.py` so a failure
names the field that moved, and the goldens are **descriptive** — they lock in
the current, measured behaviour including known era oddities, so a regeneration
diff is always read, never blindly blessed. Beyond the in-repo suite, a corpus
fingerprint assembles every sample under all `--std` presets and flag
combinations and hashes the results, so a refactor can be shown to preserve
behaviour rather than merely still compile.

---

## 7. For a maintainer

- **The bytes are the contract.** Any change gets golden + corpus proof, not a
  build. `--regen` diffs are read line by line.
- **`--std` is measured, not guessed.** A new era is a preset in `setstdformat`
  backed by real era output; place it by the gates it shares.
- **Names come from the shared table.** Don't add a private alias list — resolve
  through `universe.h` so `as` agrees with the rest of the toolchain.
- **The format is not the environment.** `as` keeps its output universal
  regardless of `$VAX11_UNIVERSE`; the runtime era belongs to `ld` (`__univ`) and
  the native executable format to `ld` as well.
