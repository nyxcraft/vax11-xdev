# vax11-addr2line

An address to a function, and to a source line where the object still says one.

    vax11-addr2line [-e file] [-f] [-a] [addr ...]

## Debug information is where the personalities diverge most

They do not merely encode it differently — they put it in **different places**.

| | a.out | ELF |
|---|---|---|
| format | **stabs**, in the symbol table | **DWARF**, in `.debug_line` |
| an entry is | an ordinary `nlist` with a type outside `N_TYPE` | a bytecode for a line-number state machine |
| so | the table `nm` reads has the answer | a separate decoder is needed |

`N_SO` names the source file, `N_SLINE` carries a line in `n_desc` and its
address in `n_value`, `N_FUN` names a function. Nothing is compressed and there
is no separate section.

**DWARF is not decoded.** When a file has `.debug_line` and this cannot read it,
that is said — rather than reporting `??:0`, which would be a lie about a file
that plainly has the information. (None of the NetBSD material here has it
anyway: those binaries carry `.gnu_debuglink`, so the debug data lives in a
separate file entirely.)

**Function attribution needs neither format.** The nearest preceding text symbol
is the enclosing function in all three, which is why `-f` works everywhere and
the line number does not — a.out by `N_TEXT`, ELF by `STT_FUNC`.

## Testing

    make check

Seven checks. Nothing in these trees carries stabs — every vintage object here
was *assembled*, not compiled — so the fixture is built by hand from 4.2BSD's
`<a.out.h>` and `<stab.h>`, the same approach `mksys3.py` takes for the System
III layout. The ELF check needs no fixture: it requires the function found at a
text address to be the one `nm` names.

Two of the checks exist because the obvious implementation passes without them:
a search that kept the *first* matching symbol rather than the greatest answers
correctly for the first function and wrongly for every one after it, and an
address *between* two line records must report the line it is inside rather
than the next one.
