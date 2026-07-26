# vax11-nm

Lists the symbols in a VAX object, or in every member of an archive, whichever
personality built it.

    vax11-nm [-agnoprux] file ...

## Two a.out formats that look identical

Both headers are 32 bytes. Both begin `0407`, `0410` or `0413`. What differs is
everything after:

| | BSD (4.0BSD–4.3BSD, Ultrix) | System III / V7 lineage |
|---|---|---|
| magic | a 4-byte `int`, so bytes 2–3 are **zero** | a 2-byte `short`, then `a_stamp` |
| symbol entry | **12** bytes | **16** bytes |
| the name | an index into a string table | **inside the entry**, 8 bytes |
| string table | after the symbols, first longword is its length | none at all |

Reading one as the other does not fail. It walks the table at the wrong stride
and reads names out of a string table that is not there, which produces
plausible garbage. So `vo_detect()` tests the stamp *and* checks that the
symbol table divides by the stride and fits inside the file — and refuses when
neither reading works, rather than picking one.

No System III VAX object survives in any tree here — that distribution's
shipped libraries are PDP-11 — so the test suite builds one by hand from its
own `<a.out.h>`. It is the only way that path gets exercised.

## Archives

Every archive personality `vax11-ar` reads, `nm` walks, tagging each symbol
with the member that defines it. The symbol directory itself is skipped: it is
`ranlib`'s index, not a member with symbols of its own.

    make check

Nine checks, including all four archive layouts and the hand-built System III
object.

---

# vax11-strip

Removes the symbol table and relocation, in place.

    vax11-strip [-d] [-x] file ...
      -d  discard only the debugger entries
      -x  discard local symbols, keep the globals

**Stripping is not truncation.** `a_syms`, `a_trsize` and `a_drsize` are part
of the header and everything after the text is found through them; a file whose
header still claims 400 bytes of symbols sends every reader past the end. The
header is rewritten as the bytes are dropped, and the test decodes it
independently to require that `a_syms` is zero *and* the file is exactly
text+data long.

`-x` is the interesting mode: it rebuilds the string table, so every surviving
BSD entry has to be renumbered into it. An entry still pointing into the old
table usually lands on a valid string — just the wrong one — so the test checks
the names that come back, not merely that names come back. System III entries
need none of this, because the name travels inside the entry.

A `0413` object keeps its 1024-byte text offset: that is a load-time promise
about page alignment, not a consequence of what follows the header.
