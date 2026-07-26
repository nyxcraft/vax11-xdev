# vax11-size

Segment sizes, across the object personalities and in both report styles.

    vax11-size [-A|-B] [-d|-o|-x] file ...
      -B  Berkeley: one line per file, text/data/bss and a total (default)
      -A  System V: one row per section, with addresses
      -d -o -x  decimal, octal, hexadecimal

**Two personalities meet here, not one.** The *object* can be either a.out
flavour or ELF, which decides where the sizes come from; and the *report* has
its own split, because Berkeley `size(1)` and System V `size(1)` disagree about
what the answer even looks like — three numbers and a total, or a row per
section. Both are provided under the flags the originals used.

## Where the numbers come from differs more than it looks

| | a.out | ELF |
|---|---|---|
| text/data/bss | **fields** in the header | **sums** over the section table |
| the rule | `a_text`, `a_data`, `a_bss` are stated | allocated + executable → text; allocated + writable → data; occupies no file space → bss |

An a.out header *states* the sizes and nothing has to be added up. ELF has no
such fields, so the three numbers are computed from the section flags — which
means a file with **no section headers** yields an error rather than a wrong
zero. A fully stripped executable still carries program headers, but those
describe what to *load*, not text against data, and reporting zeros would read
as an empty file.

`-A` on an a.out object says plainly that these are the header's own three
fields, laid out in file order, rather than pretending a.out has a section
table.

    make check

Eight checks. The one that carries most weight compares the ELF sums against
the host's own `size`: GNU reads the same file, so the arithmetic can be checked
rather than trusted — text, data and bss all match on NetBSD's `traceroute6`.
The a.out fixture uses three *different* numbers for text, data and bss so a
swapped column cannot pass by coincidence.
