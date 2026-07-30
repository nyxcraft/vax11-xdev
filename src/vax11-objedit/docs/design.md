# vax11-objedit — design

This document explains the one idea `objedit` is built on — a header field you
can change without touching anything else — and the three cases where that idea
stops. For how to *use* it, see the [user guide](user-guide.md).

The tool is one file, `objedit.c`. It uses `../../common/vaxobj.h` only to detect
the format and read a few header facts; the edits are direct byte writes at known
offsets.

---

## 1. The premise: a poke, not a rewrite

`elfedit`'s idea is that some header fields can be changed in place: the byte is
at a fixed offset, nothing in the file is *located* through it, and writing a new
value leaves the file consistent. `objedit` applies that across the VAX formats.
The safe fields:

- **a.out** — `a_entry` (offset 20) and `a_stamp` (offset 2, System III only);
- **ELF** — `e_type` (16), `e_machine` (18), the OS/ABI byte (7), and `e_entry`
  (24).

Each is written little-endian at its offset and nothing else moves. The tool
reads the whole file, pokes the requested bytes, and writes the whole buffer
back at the same size — so a field change is exactly that many bytes different
and not one more. The test suite checks this literally: after `--entry`, only
`a_entry`'s four bytes may differ from the original.

**That everything here is a poke is why this is a separate tool from
`vax11-objcopy`, not a flag on it.** objcopy rewrites files; objedit does not.
The interesting question is which header fields are *not* pokes — and refusing
those is the tool's real content.

---

## 2. The three refusals

### `--magic` to or from `0413` — it moves the file

`0407` and `0410` both put the text at file offset `sizeof(struct exec)` = 32;
`0413` (ZMAGIC, demand-paged) puts it at **1024**. So changing the magic *between*
a 0413 and a non-0413 is a layout change wearing a field change's clothes: the
one byte written would leave a header claiming one text offset while the bytes
sit at the other. The danger is that the result is not *malformed* — it passes
every structural check and simply disassembles as rubbish, which is worse than an
outright error. So `objedit` refuses it (and points at `objcopy`, which rewrites
the file). `0407 ↔ 0410` is allowed, because there the file genuinely does not
move — only the loader's read/write and page-alignment semantics change, which is
the field's whole meaning.

### `--stamp` on a BSD object — it overlaps the magic

`a_stamp` lives at offset 2. In a **System III** header that is its own field; in
a **BSD** header those two bytes are the *high half of the 4-byte magic*. Writing
a stamp there would silently corrupt the magic, so `--stamp` is refused unless the
file is System III. This is the `0413` principle in miniature: the same offset
means different things in different personalities, and a poke that is safe in one
is destructive in another.

### A field that does not belong to the format

`--machine`/`--type`/`--osabi` are ELF fields; `--magic`/`--stamp` are a.out
fields. Asking for one against the wrong format cannot corrupt anything, so it is
not a hard refusal — it is **reported and skipped**, and it makes the exit status
nonzero, while any applicable edits in the same run still apply. The nonzero exit
is deliberate: a script that asked to set the machine of an a.out and got exit 0
would believe it had, so a requested edit that did not happen is not a success —
the same reason the dangerous refusals exit nonzero.

---

## 3. `--show` is read-only

`--show` only prints; it opens the file read-only, so it inspects a file the user
cannot write — a system binary, or the read-only reference objects in the tree.
(The edit path opens `r+b`.) An earlier version opened `r+b` unconditionally and
so refused to *show* anything it could not also edit, which no reader should
require.

---

## 4. Testing

`make check` (13 checks) exercises both a.out flavours and, when the sets are
present, ELF:

- a **safe field** (`--entry`) changes and the file does not grow; a **byte-exact
  poke** check confirms *only* `a_entry`'s four bytes moved;
- `0407 → 0410` is allowed and the disassembled text is unchanged after it;
- `0413` is **refused and the file left byte-for-byte identical** — a refusal that
  still wrote something would be the worst outcome available;
- `--stamp` is refused on BSD and applied on System III;
- `--show` reads a **read-only** file;
- an inapplicable `--machine` on an a.out **exits nonzero**;
- and ELF edits (`--type`/`--machine`/`--entry`) are **read back through the host
  `readelf`** — a reader that knows nothing about how the bytes got there, the
  strongest witness that the field offsets are right.

---

## 5. For a maintainer

- **The field offsets are the contract.** a.out: `a_stamp` 2, `a_entry` 20; ELF:
  osabi 7, `e_type` 16, `e_machine` 18, `e_entry` 24. A wrong offset shows up
  immediately in the `readelf` read-back test.
- **New fields must be pokes.** Before adding one, confirm nothing in the file is
  located through it and that its offset does not mean something else in the other
  personality — otherwise it belongs in `objcopy`, which rewrites.
- **Refuse dangerously, skip harmlessly, and let the exit status tell the truth**
  — a poke that would move or overlap is a hard refusal; a field for the wrong
  format is skipped but still nonzero.
