# vax11-strings — design

This document describes how `vax11-strings` decides *what part of a file to scan*
— which is the whole problem the tool exists to solve — and how it scans it. For
how to *use* it, see the [user guide](user-guide.md).

The tool is one file, `strings.c`. It uses the shared `vo_*` reader in
`../../common/vaxobj.h` to detect the object format and locate its loaded regions,
and the archive model in `../../common/vaxar.h` to walk libraries.

---

## 1. The problem: a byte scan of an object is mostly noise

A plain scan of an a.out or ELF object reports far more than the program's
strings, and the excess is not random. An object's **symbol table is a dense
block of printable names** — every function and variable, laid out end to end. A
whole-file scan reports all of them as though the program contained each as a
string; on a small object they routinely outnumber the real strings. The string
table and (in a.out) the relocation add more of the same.

So the default is **not** a whole-file scan. `strings` reads the header, finds the
regions that get *loaded* — text and data — and scans only those, which is where a
program's own strings live. `-a` restores the whole-file scan, for when the header
is damaged or the format is one the tool does not recognise.

---

## 2. The scan

`scan()` walks a region byte by byte holding a `start` index. A byte is a string
character if it is `\t` or in `0x20..0x7e` (space through `~`); anything else — a
NUL, a newline, a control byte, a high byte — ends the current run. Counting TAB
as a string character follows 4.3-Tahoe-onward BSD and GNU `strings`; the earlier
Joy-era tool (3BSD through 4.3) excluded it. A run of at least `Minlen` characters
is printed: optionally the file/member prefix (`-f`), optionally the offset
(`-t`/`-o`) as `off + start` in the chosen radix with a fixed width, then the bytes
straight from the buffer (no copy, no length cap), then a newline. The offset is
relative to the start of the object being scanned, so for an archive member it is
member-relative.

---

## 3. Choosing the regions

### a.out

The two a.out flavours put the symbol table in different places — 12-byte entries
plus a string table (4.0BSD onward) versus 16-byte entries with inline names
(32V/3BSD/System III) — and they disagree about where it *starts*. The default
never has to know: it scans **text then data**, which come before the symbol table
in every layout, using `e.txtoff`, `e.text`, and `e.data` from the header (via
`vo_detect`). Guessing the stride instead would either scan into the symbols or
stop short of the end of the data. `-d` drops the text region and scans data only
— which is also what the original BSD `strings` scanned by *default*, before
text+data became the default at Net/2 (compilers had begun placing strings in
text).

### ELF

ELF states which sections are loaded, so the choice is *read*, not inferred: a
section is scanned when it is `SHF_ALLOC` and not `SHT_NOBITS` (and non-empty, and
within the file). That rule excludes `.symtab` and `.strtab` because they are not
allocated — by their nature, not by matching their names. `-d` additionally skips
the executable sections. This is exactly the set the host's GNU `strings -d`
scans, which is why the two agree byte-for-byte (§6).

### The whole-file fallback

`-a`, an unrecognised file, and an ELF object with no section headers all route to
one plain scan of the entire file. Reporting a file's strings wholesale is better
than reporting nothing from a file that plainly contains them.

---

## 4. Archives

`do_archive` walks the members with the same format logic `vax11-ar` uses (it
recognises `!<arch>`, the old `0177545`, and `<ar>`) and scans each object member,
tagging it under `-f` as `archive(member)`. The housekeeping members — `__.SYMDEF`,
`__.SYMDEF SORTED`, `/`, `//` — are skipped: `ranlib`'s symbol directory is a list
of names by construction, and dumping it would be the same mistake as scanning an
object's symbol table, one level up. The `<ar>` directory is delimited by
`ar_syms`, an entry **count** (12 bytes each), the reading the rest of the
toolchain uses.

---

## 5. Following `strings(1)`, not inventing

`strings` is a Berkeley tool (it first appeared in 3BSD, 1978; the AT&T lineages
had no `strings` command until Research V10's independent rewrite). Its options
accreted across the BSD releases, and this tool follows that history rather than
its own taste:

- **The whole-file flag** is `-a` (documented from 4.0BSD), and a **bare `-`**
  means the same — the original spelling, accepted by every vendor version and
  kept here.
- **`-n LEN` and `-f` are genuine BSD flags** (added at Net/2, 1991), not GNU
  inventions; **`-LEN`** — a bare `-6` — is the *oldest* min-length spelling,
  present from the start. Only **`-t radix`** is a POSIX/GNU addition this tool
  adopts; the default `Minlen` is 4, as it always was.
- **`-f` prints the filename only** — `file: string`, or `file(member): string`
  for an archive member — never a section name. (An earlier version of *this* tool
  injected the ELF section name here, which was non-standard and broke the
  `file: string` shape scripts expect.)
- **`-o` is octal offsets**, the same as `-t o`. This is the one place the vendors
  disagreed: BSD's code printed the offset in *decimal* (its pre-Tahoe man pages
  said "octal" — a documentation bug fixed at 4.3-Tahoe), while Research V10 and
  GNU print octal. This tool follows the V10/GNU reading, which is also what `-t o`
  means.

Two behaviours are deliberate departures. The **narrow default** (loaded sections,
excluding the symbol table) matches Net/2-and-later BSD and GNU's `-d`; GNU
defaults the other way (whole file), but the narrow answer is the more useful one
for an object, so it is kept — while each mode stays byte-identical to GNU where
they overlap. And **walking `ar` archives** member by member is an enhancement: no
vendor `strings` parsed archives at all — they scanned the whole `.a` as a flat
byte stream, symbol directory and all.

---

## 6. Testing

`make check` (11 checks) builds an a.out fixture with `vax11-as` containing a
symbol named `_findmebysymbolname` and two real data strings: the default must
report exactly the two strings and *not* the symbol, `-a` must then find the
symbol, and `vax11-objcopy` converts the object to the System III layout to prove
the same holds for the other a.out flavour. Every archive personality is walked,
and `ranlib`'s index confirmed skipped.

The ELF path is held to the strongest standard available: on a real NetBSD/VAX
binary the output must be **identical to the host's own GNU `strings`** in three
modes — whole-file with offsets (`-a -t x`), the default (which must equal the
host's `-d`), and `-f` — because GNU `strings` reads the same file, so the region
choice, the offsets, and the tagging can be checked rather than trusted.

Beyond the suite, the audit cross-checked 38 NetBSD/VAX ELF binaries (byte-
identical to host `strings` in all three modes) and 140 real a.out objects from
32V through V8, on each of which the default scan is a strict subset of `-a` and
omits the symbol names `-a` recovers.

---

## 7. For a maintainer

- **Region choice is the tool's whole job.** `vo_detect` gives the a.out header
  fields and the ELF section table; the accounting (which regions, in which mode)
  is in `do_object`. A format or field question belongs in `vaxobj.h`; a
  what-to-scan question belongs here.
- **`scan()` is format-blind** — it takes an offset, a length, and the labels for
  `-f`. Everything format-specific is decided before it is called.
- **Hold the ELF output to `cmp` against the host `strings`** in the default, `-a`,
  and `-f` modes — that is what pins the loaded-section rule and the option
  formats, and it is what flagged the non-standard `-f` output.
- **The narrow default is deliberate** (BSD-style, not GNU's whole-file default);
  keep it, and keep each mode matching GNU where they overlap.
