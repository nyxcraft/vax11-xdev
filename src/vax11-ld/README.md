# vax11-ld

Links VAX a.out objects and archives into an executable.

    vax11-ld [-o out] [-e sym] [-N] [-r] [-s] [-L dir] [-l lib] file ...

## The three jobs

**Resolve.** Every undefined symbol must find a definition. Archives are swept
**repeatedly** until a sweep adds nothing — a member pulled in to satisfy one
symbol arrives with undefined symbols of its own, possibly naming a member
*earlier* in the same archive. A single pass links libraries that happen to be
in dependency order and fails on the ones that are not.

### Libraries and the ranlib index

`-L dir` and `-l name` find `libname.a`, and if it carries a `__.SYMDEF` the
linker **uses it** rather than reading every member's symbol table on every
sweep. That is the whole reason [`vax11-ranlib`](../vax11-ranlib/) exists, and
it makes the two tools an end-to-end pair rather than two that merely agree on
a format.

**A stale index is the hazard.** `__.SYMDEF` records *offsets*, so an archive
edited after `ranlib` ran points at whatever now sits at them. Every offset is
checked to land on a real member header before it is believed, and **one bad
offset abandons the index entirely** — falling back to scanning, which is
slower and always right. Trusting half a stale index would pull in arbitrary
members, which links and then fails somewhere unrelated.

**Lay out.** All text, then all data, then all bss. Each object's segments move
by a different amount, and that amount is exactly what a non-external relocation
adds.

**Relocate.** For each record: add the resolved symbol value if external, or the
distance that segment moved if not. a.out relocation is **additive** — the
addend is already in the bytes — so the patch reads what is there and adds
rather than replacing.

### The pc-relative trap

The pc bias is **already in the addend**. The assembler stored
`S_assumed(0) − (r_address + size)`, so the field is correct for an object
loaded at zero. What must come off is not the location's address but the
**distance the location moved** — the base its segment was placed at.

Subtracting `at + size` instead double-counts the bias. The result still looks
like a plausible displacement and lands short of the target by exactly the
field's own offset, so the file links, disassembles, and crashes. That was the
first version's bug, and the disassembler showed it as `calls $0,_start+13`
where `_puts` was at `0x14`.

## Testing

    make check

Eleven checks — and the decisive one is not that a file comes out with plausible
bytes. It is that **`vax11-apsim` runs the linked program** and it prints what
the source says it should. A linker can get every symbol right and still emit an
image that faults; nothing short of executing it will say so. Having the
simulator in the same tree makes that a normal test rather than an ambition.

Four more guard the failures that look like successes: an **undefined symbol
stops the link** rather than resolving to zero (which would link, run, and die
somewhere else entirely); a library member that satisfies nothing **stays out**,
whether selected by scanning or through the index; and a **deliberately
corrupted `__.SYMDEF`** must be rejected with the link still succeeding by the
scanning path.

## Output magics

    -N   0407  OMAGIC, data packed straight after text
    -n   0410  NMAGIC, read-only text, data on the next page
    -z   0413  ZMAGIC, demand paged, text at file offset 1024

The magic is **not a label** — it decides where data lives. For `0410` and
`0413` the data address is rounded up to a page. Taking that from the host's
page size instead would produce a file that loads on the machine that built it
and nowhere else.

The rounding has to reach relocation too, not just the header: a data symbol
sits at the rounded address, so a linker that wrote the magic byte and kept the
`0407` layout emits a program that links, loads, and reads the wrong bytes. The
test checks a data symbol's address moves from `0x28` to `0x200`, and runs all
three under the simulator.

## The universe: a native executable, from universal objects

The inputs — the libc, crt0, everything `vax11-cc` compiles — are one universal
format (`0407`, BSD string-table symbols), so they all link together; the era is
carried only as the `__univ` value stamped in (see [the libc universe
design](../vax11-libc/) — one `libc.a` dispatches on it at run time). But the
**executable** has to be what the target era's own kernel loads, so `--universe`
(or `$VAX11_UNIVERSE`) makes ld convert the final image to that era's **native
format** — magic, data page, and symbol-table shape together, measured against
each era's real `/bin` and its `a.out.h`:

| era | magic | data page | symbols |
|---|---|---|---|
| System III, System V.2 | `0407` OMAGIC | packed | 8-char inline names |
| V7 / 32V, 3BSD | `0410` NMAGIC | 512 / 1024 | 8-char inline names |
| 4.0BSD and later | `0413` ZMAGIC | 1024 | string table |

ZMAGIC also rounds the text segment up to the page so the data starts
page-aligned in the file — what a demand-paging kernel maps, exactly as the real
4.x ld did. `apsim`'s loader rounds by the identical rule, so what ld writes is
what the target loads. `-N`/`-n`/`-z` override the magic; `-r` output is a
relocatable object and stays universal, as do all the intermediates.

## `-r`, relocatable output

Every relocation record is carried out with `r_address` moved to where the field
now sits and `r_symbolnum` **renumbered into the output's symbol table**. That
renumbering is the part that must be right: an index left pointing into the
input object's table names some unrelated symbol in the result, and relinks
without complaint.

Undefined symbols are permitted — that is what `-r` is for — and the whole
global table goes out, defined or not, in a fixed order, because that order is
exactly what the renumbered indices refer to. Dropping the undefined entries
would shift every index after them.

### The addend moves with the field

A pc-relative addend is tied to **where its field sits**: the assembler stored
`−(r_address + size)`. `-r` moves fields, so the addend has to move with them or
the next link resolves short by exactly that distance.

This is the same bias trap as the direct path, one link later — and quieter,
because the intermediate object looks perfectly well formed. It was the first
version's bug: `pushab _msg` came back as `pushab 60`.

## Not yet

The a.out output covers the classic universes (V7 through 4.4BSD and Ultrix);
the NetBSD/OpenBSD a.out variants (MID-tagged QMAGIC) are not reproduced — their
ELF form is the usual modern path. **ELF linking is not attempted** — see below.

## ELF

**Static ELF32-VAX linking works.** ELF inputs are detected and taken through a
separate path: allocated sections are merged by **flag** — executable first, so
the text is one run and the entry is the start of the image — symbols resolve
per *section* rather than per segment, and `.rela` records are applied and
written into an `ET_EXEC` with one `PT_LOAD`.

Three differences from the a.out path actually bite:

| | a.out | ELF |
|---|---|---|
| sections | three sizes in a header | found by flag, and **summed** |
| addends | in the **bytes** — relocation *adds* | in the **record** — relocation *writes* |
| symbols | value is a segment address | value is an offset **within its section** |

Reading a RELA addend as if it were in the bytes counts an addend that is not
there, and lands somewhere plausible.

**There are no ELF/VAX relocatables in any tree here**, so the test inputs are
made by converting real assembled objects with
[`vax11-objcopy`](../vax11-objcopy/) `-O elf32-vax`. That is why the converter
was written first: linking against files nothing else could read would have
tested this against itself. The chain the suite exercises is
`as → a.out → objcopy → ld → ET_EXEC → apsim`, and the last step has to print
the program's message.

Mixing a.out and ELF inputs in one link is refused; `objcopy` is the converter.

### Not attempted

Dynamic linking — a `.dynamic` section, `.got`/`.plt`, symbol versioning, an
interpreter. Those are what NetBSD's own binaries use, and a linker that did
some of them would produce files that load and misbehave rather than files that
fail.
