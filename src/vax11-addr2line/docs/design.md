# vax11-addr2line — design

This document describes how an address becomes a function and a line: the symbol
lookup that works on any format, the stabs decoding that gives a.out its line
numbers, and why ELF's line numbers are declined rather than guessed. For how to
*use* it, see the [user guide](user-guide.md).

The tool is one file, `addr2line.c`, over the shared `../../common/vaxobj.h`
reader.

---

## 1. Debug information is where the personalities diverge most

The formats do not merely *encode* debug information differently — they keep it in
different places:

| | a.out | ELF |
|---|---|---|
| line format | **stabs**, carried *in the symbol table* | **DWARF**, in `.debug_line` |
| an entry is | an ordinary `nlist` with a type outside the `N_TYPE` mask | a bytecode for a line-number state machine |
| so | the same table `nm` reads has the answer | a separate decoder is needed |

The function, by contrast, needs neither — which is why it is answered first and
always.

---

## 2. The function: nearest preceding text symbol

`func_at` returns the defined text symbol with the greatest value not above the
target — the enclosing function in every format, and it needs only a symbol table
(so it keeps working when the debug entries are gone).

The one correctness subtlety is *what counts as a text symbol*, and it differed by
format until this audit:

- **a.out** uses `N_TEXT` (skipping the stabs entries, which have types outside
  the `N_TYPE` mask) — any global or local text symbol.
- **ELF** used `STT_FUNC` — and that was too strict. NetBSD's `_init` and `_fini`
  are hand-written crt code left `STT_NOTYPE`, so a `FUNC`-only test skipped them
  and blamed the previous function for an address inside them. The fix is to count
  **any symbol in an executable section** — the `T`/`t` letter `vo_typechar_elf_sec`
  assigns, exactly `nm`'s text view and the analogue of the a.out `N_TEXT` test.
  With it, function attribution matches `nm` on every NetBSD binary tried.

Ties — aliases like `_start` and `__start` at one address — resolve to whichever
comes later in the table; either name is correct for that address.

---

## 3. The a.out line: stabs

`line_at` walks the symbol table: an `N_SO`/`N_SOL` entry sets the current source
file, and each `N_SLINE` entry carries a line in `n_desc` and its address in
`n_value`. The answer is the `N_SLINE` with the greatest address at or below the
target — the line the address is *inside*, not the next one — reported with the
file that was current when that entry was seen. Because the table is scanned in
order and stabs are emitted file-then-lines, the current file at the chosen
`N_SLINE` is the right one. Nothing is compressed and there is no separate
section, so the table `nm` reads has the whole answer.

---

## 4. The ELF line: DWARF, declined

DWARF `.debug_line` is a bytecode for a line-number state machine — a materially
larger undertaking than stabs — and this tool does not decode it. That is a
deliberate limit, not an oversight, and it is stated rather than hidden: when a
file carries `.debug_line`, the answer is `??:0 (DWARF in .debug_line is not
decoded)` rather than a bare `??:0` that would read as "this file has no line
information" — a lie about a file that plainly has it.

The limit costs nothing on the material at hand: **no ELF binary in the reference
sets carries any line information** at all — not `.debug_line`, not `.stab`. Those
NetBSD binaries keep their debug data in *separate* files named by
`.gnu_debuglink`, so even a full DWARF decoder would find nothing to read in them
and return `??:0` just the same. The function is attributed regardless, which is
what an address lookup on a production binary can actually offer.

---

## 5. Testing

`make check` (8 checks) builds a stabs object by hand — nothing in the reference
trees carries stabs, since every vintage object here was *assembled*, not compiled
— from 4.2BSD's `<a.out.h>`/`<stab.h>`, the way `mksys3.py` builds the System III
layout. Two checks exist because the naive version passes without them: a lookup
that kept the *first* matching symbol answers the first function correctly and
every later one wrongly, and an address *between* two line records must report the
line it is inside. Function attribution on ELF is checked against `nm` on the real
NetBSD sets, and a dedicated check confirms an address in `_fini` — the `STT_NOTYPE`
case the audit fixed — attributes to `_fini`.

---

## 6. For a maintainer

- **Function first, and format-agnostically.** The nearest-preceding-text-symbol
  lookup is the durable part; keep it working without debug info.
- **Text means "in an executable section", not `STT_FUNC`** for ELF — go through
  `vo_typechar_elf_sec` so it matches `nm` and catches `_init`/`_fini`.
- **Decline DWARF honestly.** If line decoding is ever added, keep the current
  "has `.debug_line` but undecoded" message as the fallback; a bare `??:0` must
  keep meaning "no line information present".
- **stabs live in the symbol table** — `N_SO` for the file, `N_SLINE` for the
  line; the answer is the greatest `N_SLINE` at or below the address.
