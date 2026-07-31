# vax11-ld — design

This document explains what `vax11-ld` does, the three jobs every link performs,
the relocation trap that defines it, how it converts universal objects into a
target era's native executable, and the ELF path — static and dynamic. For how
to *use* it, see the [user guide](user-guide.md).

The whole linker is `ld.c`; object formats come from `../common/vaxobj.h` and
`a.out.h`, the archive format from `../common/vaxar.h`.

---

## 1. The three jobs

**Resolve.** Every undefined symbol must find a definition. Archives are swept
**repeatedly** until a sweep adds nothing — a member pulled in to satisfy one
symbol arrives with undefined symbols of its own, possibly naming a member
*earlier* in the same archive. A single pass links libraries that happen to be
in dependency order and fails on the ones that are not.

**Lay out.** All text, then all data, then all bss. Each object's segments move
by a different amount, and that amount is exactly what a non-external relocation
adds.

**Relocate.** For each record: add the resolved symbol value if external, or the
distance that segment moved if not. a.out relocation is **additive** — the
addend is already in the bytes — so the patch reads what is there and adds rather
than replacing.

### Libraries and the ranlib index

`-L dir` and `-l name` find `libname.a`, and if it carries a `__.SYMDEF` the
linker **uses it** rather than reading every member's symbol table on every
sweep. That is the whole reason [`vax11-ranlib`](../../vax11-ranlib/) exists.

A **stale index is the hazard**: `__.SYMDEF` records *offsets*, so an archive
edited after `ranlib` ran points at whatever now sits at them. Every offset is
checked to land on a real member header before it is believed, and **one bad
offset abandons the index entirely** — falling back to scanning, which is slower
and always right. Trusting half a stale index would pull in arbitrary members.

---

## 2. The pc-relative trap

This one record defines the linker, because getting it subtly wrong links,
disassembles, and *then* crashes. The pc bias is **already in the addend**: the
assembler stored `S_assumed(0) − (r_address + size)`, so the field is correct for
an object loaded at zero. What must come off is not the location's address but
the **distance the location moved** — the base its segment was placed at.

Subtracting `at + size` instead double-counts the bias. The result still looks
like a plausible displacement and lands short of the target by exactly the
field's own offset. That was the first version's bug, and the disassembler
showed it as `calls $0,_start+13` where `_puts` was at `0x14`.

---

## 3. The universe: a native executable from universal objects

A **universe** is a VAX UNIX era, and it is two independent things (see the
[cc design](../../vax11-cc/docs/design.md)); ld owns both ends of it.

The **inputs** — the libc, crt0, everything `vax11-cc` compiles — are one
*universal* format (`0407`, BSD string-table symbols), so they all link together;
the era is carried only as the **`__univ`** value ld stamps in, an absolute
symbol whose value is the era id, which the one universal `vax11-libc` reads at
run time to dispatch the calls whose ABI moved. `--universe=E` / `-u E`, or the
`VAX11_UNIVERSE` that `vax11-universe` exports, selects it; the name resolves
through the one shared table (`../common/universes.tsv`), so every alias the rest
of the toolchain takes (`4.2`, `v7`, `tahoe`, `ult`, …) is taken here too.

The **executable**, though, has to be what the target era's own kernel loads, so
ld converts the final image to that era's **native a.out format** — magic, data
page, and symbol-table shape together, measured against each era's real `/bin`
and its `a.out.h`:

| era | magic | data page | symbols |
|---|---|---|---|
| System III, System V.2 | `0407` OMAGIC | packed | 8-char inline names |
| V7 / 32V, 3BSD | `0410` NMAGIC | 512 / 1024 | 8-char inline names |
| 4.0BSD and later | `0413` ZMAGIC | 1024 | string table |

ZMAGIC also rounds the text segment up to the page so the data starts
page-aligned in the file — what a demand-paging kernel maps, exactly as the real
4.x ld did. `apsim`'s loader rounds by the identical rule, so what ld writes is
what the target loads. `-N`/`-n`/`-z` override the magic; `-r` output is a
relocatable object and stays universal, as do all the intermediates. Reading is
symmetric: ld takes **both** input nlist shapes — the pre-4.0 inline-name form
and the 4.x string table — and `--std=E` tells it which data-page rounding the
inputs were assembled from (an input property, distinct from the runtime era).

**NetBSD/OpenBSD a.out is a fourth native shape.** Their pre-ELF eras
(`netbsdaout`, `openbsd`) did not use the plain `0413` above: the machine id and
flags are packed into a **big-endian** first longword (`htobe32(MID_VAX<<16 |
ZMAGIC)`), and — unlike classic ZMAGIC's 1024-byte file hole — the 32-byte header
maps as the head of the text segment, so the whole image loads at `0x1000` (page
0 unmapped, the null-pointer trap) with the entry just past the header. ld lays
these out from a `0x1020` text base and rounds to the 4K VAX a.out page; the
MID-aware magic decoder is shared in `vaxobj.h`, so every reader here takes it.
Only these two a.out eras get it — the ELF eras (`netbsd15elf`/`netbsd`,
`openbsdelf`/`openbsd64`) go through `elf_link()` and never reach the a.out
writer.

---

## 4. `-r`, relocatable output

Every relocation record is carried out with `r_address` moved to where the field
now sits and `r_symbolnum` **renumbered into the output's symbol table**. An
index left pointing into the input object's table names some unrelated symbol in
the result, and relinks without complaint. Undefined symbols are permitted, and
the whole global table goes out — defined or not, in a fixed order — because that
order is exactly what the renumbered indices refer to.

**The addend moves with the field.** A pc-relative addend is tied to *where its
field sits* (`−(r_address + size)`); `-r` moves fields, so the addend has to move
with them or the next link resolves short by exactly that distance — the same
bias trap as §2, one link later and quieter, because the intermediate looks
perfectly well formed.

---

## 5. ELF32-VAX: static and dynamic

ELF inputs are detected and taken through a separate path; **mixing a.out and ELF
inputs in one link is refused** ([`vax11-objcopy`](../../vax11-objcopy/) is the
converter). Three differences from the a.out path actually bite:

| | a.out | ELF |
|---|---|---|
| sections | three sizes in a header | found by flag, and **summed** |
| addends | in the **bytes** — relocation *adds* | in the **record** — relocation *writes* |
| symbols | value is a segment address | value is an offset **within its section** |

Reading a RELA addend as if it were in the bytes counts an addend that is not
there. Allocated sections are merged by flag — executable first, so the text is
one run and the entry is the start of the image — symbols resolve per *section*,
and `.rela` records are applied.

**Static** ELF produces an `ET_EXEC` with one `PT_LOAD`. **Dynamic linking is
implemented** — this is what NetBSD/OpenBSD binaries actually use:

- `-shared` emits an `ET_DYN` linked at zero; `-soname` writes `DT_SONAME`;
  `-dynamic-linker` sets the `PT_INTERP` string; `-l`/`-R` record `DT_NEEDED`.
- A depended-on shared object is opened, its `PT_DYNAMIC` walked for its symbol
  and string tables and hash, and its exports used to resolve.
- The output carries a `.dynamic`, a `.dynsym`/`.dynstr`, a symbol **hash**
  table, a `.got`/`.plt`, and the four VAX dynamic relocs — `R_VAX_RELATIVE`
  (one per absolute site, collected in a pre-pass), `R_VAX_GLOB_DAT`,
  `R_VAX_JMP_SLOT`, and `R_VAX_COPY` (for an `STT_OBJECT` imported into the
  executable, so its address stays fixed). Text stays read-only (**W^X**): the
  relocated data — GOT and dynamic tables — is placed in the writable segment.

The runtime linker itself (`ld.elf_so`) is loaded and run in the `rtld` test, so
the whole chain — link a dynamic executable against a shared object, load it
under `apsim`, let the interpreter relocate it, and run — is exercised end to end.

---

## 6. Testing

`make check` — the decisive check is never that a file comes out with plausible
bytes; it is that **`vax11-apsim` runs the linked program** and it prints what
the source says. A linker can get every symbol right and still emit an image that
faults. The suite covers: the three output magics and the universe's **native**
format (magic + symtab shape) run per era; **`oldin`** (ld reads a pre-4.0
inline-name input symtab); **`elfout`** (an ELF-universe link is ELF and runs);
**`midtag`** (openbsd/netbsdaout emit a `MID_VAX`-tagged a.out — first word `00
96 01 0b`, `_start` at `0x1020` — that runs) and **`midtag-read`** (das and
objread decode it back); **`alluniv`** (all 26 universes link the same objects
and run); the failures that
*look* like successes — an undefined symbol **stops** the link, a member that
satisfies nothing **stays out**, a corrupt `__.SYMDEF` is **rejected** with the
scan still linking; and the full dynamic path (shared objects, PLT/GOT, the four
relocs, the hash table, copy relocations, and `ld.elf_so` itself).

---

## 7. For a maintainer

- **Run it, don't inspect it.** A link that produces plausible bytes and faults
  is the failure mode; every functional test ends in `apsim`.
- **The pc bias is in the addend.** Subtract the segment's *move*, not the
  location's address. This is the bug that keeps coming back (§2, §4).
- **Universe = runtime + native output; intermediates stay universal.** `--std`
  is the input rounding, `--universe` the runtime era and the native output
  format. Do not tie the intermediate object format to the environment.
- **a.out relocation adds; ELF RELA writes.** Do not read a RELA addend from the
  bytes.
- **NetBSD/OpenBSD a.out is MID-tagged.** `--universe=openbsd` and
  `--universe=netbsdaout` (the pre-ELF eras) emit a real `MID_VAX`-tagged a.out,
  not the plain `0413` the classic eras use: the machine id and flags pack into
  a **big-endian** first longword (`htobe32(MID_VAX<<16 | ZMAGIC)`), the 32-byte
  header maps as the head of the text segment, and the image loads at `0x1000`
  (page 0 unmapped) — the layout the kernel's `N_TXTADDR`/`N_DATADDR` compute.
  The MID-aware magic lives in `vaxobj.h` (`vo_midmag`), so nm/objdump/strip/
  size read it; apsim, das and objread decode it too. It is verified by the
  **round-trip** — `apsim` loads what ld writes and runs it — because there is no
  real NetBSD-1.x/OpenBSD-a.out VAX binary here to byte-diff against; fidelity
  rests on the shipped `exec_aout.h` and that round-trip. ld emits ZMAGIC (the
  header's well-specified demand-load form), not the deprecated QMAGIC.
