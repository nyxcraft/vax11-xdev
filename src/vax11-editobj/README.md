# vax11-editobj

Change header fields in place, in whichever personality the file is. Named to
pair with [`vax11-objread`](../vax11-objread/) — that one shows the header, this
one edits it.

    vax11-editobj [--entry N] [--magic N] [--stamp N]
                  [--machine N] [--type N] [--osabi N] file ...
    vax11-editobj --show file ...

## The premise, and where it stops

`elfedit`'s idea is that some header fields can be changed without touching
anything else: the byte is in a known place, nothing is computed from it, and
writing a new value leaves the file consistent. Across these formats the
interesting part is which fields are **not** like that.

| field | in place? |
|---|---|
| `a_entry`, `a_stamp`, `e_machine`, `e_type`, `e_osabi` | **yes** — nothing is located through them |
| `a_magic` between `0407` and `0410` | **yes** — both put the text at offset 32 |
| `a_magic` to or from **`0413`** | **no, and refused** |

A `0413` object starts its text at **1024**, where the others start at 32. So
changing that magic is a layout change wearing a field change's clothes: writing
just the field leaves a header describing one layout and contents in the other.
The result still passes every validity check and disassembles as rubbish, which
is what makes it dangerous rather than merely wrong. Converting properly means
rewriting the file, which is [`vax11-objcopy`](../vax11-objcopy/)'s job.

**That distinction is why this is a separate tool rather than a flag on
objcopy**: everything here is a poke, and a poke that would relocate the file is
not one.

Two fields are refused across personalities for the same reason in miniature.
`a_stamp` is a System III field — in a BSD header those two bytes are the *top
half of the magic*, so writing a stamp there would silently corrupt it. And
`--machine`/`--type`/`--osabi` are reported rather than applied when the file is
a.out.

    make check

Nine checks. The one that matters most requires the `0413` attempt to fail *and*
leave the file byte-for-byte unchanged — a refusal that still wrote something
would be the worst outcome available.
