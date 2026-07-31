# vax11-das — design

This document explains what `vax11-das` is, the three input shapes it reads, the
one thing it is strict about (round-tripping through `as`), and the universe
dimension a disassembler has: reading every era's object format. For how to
*use* it, see the [user guide](user-guide.md).

The source is a single `das.c`; the instruction set comes from the shared
`../common/vaxisa.h` (which pulls in `instrs`/`instrs.esc`), and the on-disk
header/nlist layout from `../common/a.out.h` and the host's `ar.h`.

---

## 1. What it is

`vax11-das` is the **inverse of `vax11-as`**: it reads a VAX object and prints
the instructions back. It decodes through the *same* instruction tables the
assembler encodes from (`vaxisa.h`), so the two agree by construction on operand
forms, addressing modes, and the full ISA — G/H floating and the vector unit
included. It reads the on-disk formats explicitly (`int32_t`/`uint32_t`, never a
struct overlay of the host's own `long`), so it is correct on the LP64 host.

---

## 2. Three input shapes

- **A bare object (`.o`)** disassembles to one listing.
- **A linked `a.out`** is split back into per-object listings using the `N_FN`
  file-name symbols `ld` leaves in the symbol table — each marks where an input
  object's text began. With no `N_FN` boundaries it is one listing.
- **An archive (`.a`)** disassembles each member to its own listing. Both archive
  formats are handled: the 4.0+ portable `!<arch>\n` with the 60-byte ASCII
  header (and the `__.SYMDEF` ranlib member skipped), and the pre-4.0 32V/3BSD
  archive — 4-byte magic `0177545`, then a 32-byte **binary** header.

Debugging symbols label functions (text), variables (data/bss), and branch and
call targets. A single listing goes to stdout; when there are several to
separate, each is written to its own `<stem>.<object>.dis` file, and `-p` forces
them all to stdout instead.

---

## 3. The universe dimension: two symbol-table formats

A disassembler answers to the **universe** exactly where the object format does,
and for `das` that is the **symbol table**. The VAX object grew a new nlist
shape across the releases (see the [as design](../../vax11-as/docs/design.md) and
`vaxobj.h`):

- **pre-4.0 (32V/System III/3BSD)** — a **16-byte** nlist with the name stored
  **inline** in an 8-char field, and *no* string table;
- **4.0BSD and later** — a **12-byte** nlist whose first word is an offset into a
  **string table** that follows the symbols.

`das` reads both. Now that `vax11-ld` writes each era's *native* executable —
OMAGIC/NMAGIC/ZMAGIC, and the pre-4.0 inline symtab for the early universes —
this is not a museum concern: it is what `das e.sys3` versus `das e.bsd43` hit
every time.

The formats are told apart the way `vaxobj.h` does: a 4.0+ object has a string
table (at least its 4-byte length word) after the symbols, and a pre-4.0 one has
nothing. The subtlety `das` was **getting wrong** — and now gets right — is
*which end* to measure against. Testing "does the file end right after the
symtab" is fine for a bare object but false for every archive member except the
last, where the next member follows: a non-last 32V/3BSD member's inline symtab
was then read as the string-table form, yielding garbage names and a wrong text
boundary. The bound is the **object's** end (for an archive member, its header's
size field), not the file's — `readsyms` now takes it explicitly.

**NetBSD/OpenBSD a.out has a third first-word encoding.** Their pre-ELF eras
stamp the machine id into a **big-endian** first longword (`htobe32(MID_VAX<<16 |
magic)`) instead of a plain little-endian magic, and map the 32-byte header as
the head of the text segment, so the image loads at `0x1000` (`vaxobj.h`'s
`vo_midmag` decodes it; `das` shares the same idea). `das` recognises that word,
reads the real magic out of it, and treats the `0x1000` load address exactly like
a system-space **kernel bias** — it subtracts it from every text/data/bss symbol
and from the entry to reach its 0-based per-segment model, so the header shows as
the leading bytes of `.text`, `_start` follows it, and the pc-relative calls
resolve unchanged.

---

## 4. The round-trip guarantee

Because `das` decodes from the assembler's own tables, its `-a` (reassemblable)
output is a faithful inverse: **`as → das -a → as` reproduces the object byte for
byte.** That is the strongest correctness statement available for a
disassembler — a wrongly decoded operand produces assembly that reassembles to
*different* bytes, which nothing short of the round-trip catches — and it is the
first test in the suite. (Where two mnemonics share an opcode — `clrl`/`clrf`,
or a `jxx` written as its real branch — `das` prints one spelling; it reassembles
to the same bytes, so the round-trip still holds.)

---

## 5. ELF32-VAX

`das` also reads **ELF32-VAX** — the `vax11-as -melf` output and `vax11-ld`'s
ELF for the NetBSD/OpenBSD universes. The **decoder is unchanged**: an ELF front
end fills the *same* segment/symbol globals the a.out path does, so every operand
form already works. Two shapes:

- **A relocatable object** (`as -melf`) has `.text`/`.data`/`.bss` in the section
  table at address 0, section-relative symbols, and RELA relocations. Each symbol
  is normalised into das's address space (subtract its section's `sh_addr`, add
  the preceding segments' sizes); the RELA entries become das's relocations — a
  reloc against a **named** symbol is the external form (used by name, so
  `calls $0,_ext` comes out symbolic), one against a **section** symbol is the
  non-external form (resolved back to the symbol at the target address, so
  `movl _d,r0` does too). The result is as fully symbolised as an a.out `.o`.
- **A linked image** (`ld`'s ELF) has **no section headers** — only PT_LOAD
  program segments and, typically, no symbol table. das takes the executable and
  writable LOAD segments from the program header. The executable LOAD maps from
  file offset 0, which includes the ELF header and the program-header table, so
  das **skips exactly that preamble** — its end is `phoff + phnum·phentsize` —
  and disassembles the rest; `markcode`'s entry-following and linear sweep then
  sort code from data over the whole code region. Skipping the *header* rather
  than everything up to the *entry* is deliberate: the entry is one point, and a
  routine placed before it (one the entry calls) is still code and must still be
  disassembled. Stripped, so the labels are synthetic, but all the code decodes.

das works in one address space with text at 0. For a.out — and for our own ELF,
whose linker lays text and data page-contiguous — data follows text immediately,
so the data base is `Tsize` and bss's is `Tsize+Dsize`. But a **third-party ELF**
can leave a real vaddr **gap** between the segments, and a text→data reference
then resolves into that gap, not to `Tsize+offset`. So the data and bss bases are
kept **explicit** (`data_vaddr − text_vaddr`, `bss_vaddr − text_vaddr`) rather
than assumed; for the contiguous case they come out to exactly the old values, so
every a.out path is byte-for-byte unchanged (the golden roundtrip proves it). The
crafted `mkgap.py` fixture — text at `0x1000`, data at `0x8000` — is the test.

Symbols are kept in file order because relocation indices reference them there;
section symbols carry an empty name and so label nothing.

---

## 6. Testing

`make check` (8 checks). **`roundtrip`** is the keystone: `as → das -a → as`
byte-identical. **`decode`** confirms labels and instructions resolve.
**`oldsym`** reads a bare 32V object's inline-name symbol; **`ararchaic`** reads
*two* 32V objects inside an archive and requires both to resolve — the regression
test for the object-end fix of §3. **`universe`** disassembles `vax11-ld`'s native
output for `sys3`/`32v`/`3bsd`/`bsd42`/`bsd43` and requires the symbols to label.
**`elf`** decodes an `as -melf` object and requires both a named external
(`_ext`) and a section reference (`_d`) to symbolise; **`elflink`** disassembles a
linked, stripped ELF's code including a routine before the entry; **`elfgap`**
(from `mkgap.py`) requires a text→data reference across a segment vaddr gap to
resolve to its symbol.

---

## 7. For a maintainer

- **Decode from `vaxisa.h`, always.** The agreement with `as` — and the
  round-trip — depends on the one shared instruction table.
- **The object end is not the file end.** Any format probe that walks off the
  symtab must bound against the object (or archive member), or it breaks on all
  but the last member.
- **Both nlist shapes are live.** The pre-4.0 inline symtab is what the early
  universes' native objects use; do not assume the 4.x string table.
- **ELF reuses the decoder.** The ELF path only fills the segment/symbol
  globals; it never touches instruction decoding. Keep it that way — a second
  decoder would be a second thing to keep in step with `as`.
- **The segment bases are explicit (`Daddr`/`Baddr`), not `Tsize`.** They default
  to the contiguous values, so a.out is unchanged; do not fold them back into a
  `Tsize+…` assumption, or a gapped ELF mis-resolves its cross-segment references.
