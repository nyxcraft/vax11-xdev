# vax11-size — design

This document describes how `vax11-size` arrives at an object's segment sizes:
the two independent personalities it straddles, where the numbers come from in
each object format, the section rule behind the System V report, and how the
result is checked. For how to *use* it, see the [user guide](user-guide.md).

The tool is one file, `size.c`. It leans on the shared `vo_*` reader in
`../../common/vaxobj.h` for format detection and the a.out header fields, and on
the archive model in `../../common/vaxar.h` to walk libraries.

---

## 1. Two personalities, not one

`size` sits at the crossing of two independent splits, and it is worth being
explicit that they are independent:

- **the OBJECT** can be either a.out flavour or ELF — this decides *where the
  numbers come from*;
- **the REPORT** can be Berkeley or System V — this decides *what the answer
  looks like*.

The report split is historical, and the vendor trees pin it down. Berkeley
`size` took **no options at all**: from 4.0BSD it printed the `text data bss dec
hex` table this tool's `-B` reproduces (earlier Research and 32V/3BSD versions
printed a summed `text+data+bss = total` line, in decimal with an octal or hex
echo). System V `size` was COFF-based and section-driven, and took `-o`/`-d`/`-x`
for radix but had no report-style flag. The `-A`/`-B` selectors themselves are
GNU binutils' invention — `-A` for the System V "sysv" per-section style, `-B`
for Berkeley (the default) — and this tool follows GNU's spelling. `-B`/`-A`
select the report and combine freely with either object format: a Berkeley line
for an ELF file, or a System V per-section listing for an a.out file, both work.

---

## 2. Where the numbers come from

This is the part that differs more than it looks.

**a.out** — `a_text`, `a_data`, and `a_bss` are *fields* in the 32-byte header
(the same three offsets in both the pre-4.0 and the 4.0-onward layouts). The
header states the sizes; nothing has to be added up. `vo_detect` fills them into
`struct vo_exec` and `size` reads them straight out. This is exact for every
a.out era — 32V, 3BSD, System III (still a.out; the COFF split came only with
System V), the 4.x BSDs, and on through the later universes this toolchain
targets — because the field positions never moved.

**ELF** — there are no such fields. A section counts toward:

- **bss** if it occupies no file space (`SHT_NOBITS`);
- **text** if it is allocated and executable — *or* allocated and read-only
  (`.rodata`), which `size` folds into text the way GNU `size` does;
- **data** if it is allocated and writable.

So the three Berkeley numbers are **sums over the section table**, restricted to
allocated sections. A stripped executable can still carry program headers (which
say what to *load*, not text against data), so a file with **no section headers**
is reported as such rather than shown as three zeros — zeros would read as an
empty object.

---

## 3. The System V listing, and why its Total is larger

The Berkeley sums are over *allocated* sections only. The System V report answers
a different question — it is a section inventory — and so it lists more.

`size -A` lists **every section the format exposes**, with two exclusions that
match what GNU `size` (through BFD) does:

- the **index-0 null** section header (`SHT_NULL`), which is a placeholder;
- the **non-allocated symbol and string tables** — `.symtab`, `.strtab`,
  `.shstrtab` (type `SHT_SYMTAB`/`SHT_STRTAB` without `SHF_ALLOC`) — which are
  folded into the symbol-table representation and not shown as sections. The
  *allocated* string/symbol tables (`.dynstr`, `.dynsym`) are ordinary sections
  and stay listed.

Everything else is listed, **including non-loaded content sections** (`.comment`,
`.ident`, `.gnu_debuglink`) and even **zero-size** sections (`.note.GNU-stack`).
Because the System V **Total sums every section listed**, not just the loaded
segments, it is legitimately *larger* than the Berkeley total. Conflating the two
— totalling text+data+bss and dropping the non-loaded sections — was a real bug;
the two totals are computed from different sets on purpose.

For an a.out object, which has no section table, `-A` synthesises the three
sections `.text`/`.data`/`.bss` from the header fields, at running addresses
(`.text` at 0, `.data` after it, `.bss` after that), rather than pretending a.out
carries a section table. There its Total and the Berkeley total necessarily
agree.

---

## 4. Radix in the Berkeley total columns

The `-d`/`-o`/`-x` flag sets the radix for the size columns via one helper
(`num`), which prefixes octal with `0` and hex with `0x`. The two Berkeley
*total* columns follow `size(1)`'s slightly asymmetric rule, verified against the
host: under `-o` the fourth column is relabelled **oct** and the total prints in
octal; under `-x` and by default it stays **dec** (decimal); the fifth column is
always the total in hex. So the header line itself depends on the radix — the
one place the column labels are not constant.

---

## 5. Archives

`do_archive` walks the members with the same format logic `vax11-ar` uses (it
recognises `!<arch>`, the old `0177545`, and `<ar>`), skips the housekeeping
members (`__.SYMDEF`, `__.SYMDEF SORTED`, `/`, `//`), and hands each object member
to `do_object`, tagging its report `archive(member)`. The `<ar>` directory is
delimited by `ar_syms`, an entry **count** (12 bytes each), the reading the rest
of the toolchain uses. Long-name resolution is not needed — the member name is
for orientation only.

---

## 6. Testing

`make check` (14 checks) builds its a.out fixture with `vax11-as` — using
`.lcomm` so text, data, and bss are three *different* numbers and a swapped
column cannot pass by coincidence — and converts it to the System III layout with
`vax11-objcopy` to prove the format *decision*, not just the arithmetic.

The ELF path is held to the strongest standard available: on a real NetBSD/VAX
binary the output must be **identical to the host's own GNU `size`** (modulo
column spacing) — in *both* reports and *every* radix, because GNU `size` reads
the same file, so the sums and the radix handling can be checked rather than
trusted. A dedicated check asserts that the System V Total *exceeds* the Berkeley
total and that `.comment` appears, guarding the §3 completeness rule specifically.
Every archive personality is walked and its member reported.

Beyond the suite, the audit cross-checked 38 NetBSD/VAX ELF binaries (identical
to host `size` in both reports, all radixes) and decoded 5295 real a.out objects
spanning 32V through V8–V10, each reporting its header fields exactly.

---

## 7. For a maintainer

- **Format detection and the a.out fields live in `vaxobj.h`** (`vo_detect` fills
  `text`/`data`/`bss`/`shnum`/`shoff`/…), shared with the other object tools. The
  ELF section walk is in `size.c` because the text/data/bss *accounting* is
  `size`-specific.
- **Two different section sets.** The Berkeley sums iterate allocated sections;
  the System V listing iterates all-but-(null, non-alloc symtab/strtab). Keep
  them separate — collapsing them reintroduces the Total bug.
- **Hold the ELF output to `cmp` against the host `size`** in both `-A` and `-B`
  across radixes — that is what caught both the `-o` total-column and the `-A`
  completeness divergences.
- **The Berkeley header depends on the radix** (`oct` vs `dec`); if you touch the
  total columns, re-check all three radixes against the host.
