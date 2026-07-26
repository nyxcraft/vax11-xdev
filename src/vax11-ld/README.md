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
`0413` the data address is rounded up to **512**, the VAX page. Taking that
from the host's page size instead would produce a file that loads on the
machine that built it and nowhere else.

The rounding has to reach relocation too, not just the header: a data symbol
sits at the rounded address, so a linker that wrote the magic byte and kept the
`0407` layout emits a program that links, loads, and reads the wrong bytes. The
test checks a data symbol's address moves from `0x28` to `0x200`, and runs all
three under the simulator.

## Not yet

`-r` and `-s` are parsed but relocation is not carried through to the output,
so a relinkable result is not yet possible. Output is BSD-format regardless of
the inputs' flavour; converting afterwards is
[`vax11-objcopy`](../vax11-objcopy/)'s job. ELF linking is a different
undertaking and is not attempted.
