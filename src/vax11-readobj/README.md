# vax11-readobj

The structures on the disk, as they actually are — for both a.out flavours and
for ELF32-VAX.

    vax11-readobj [-h] [-S] [-s] [-r] [-p] [-A] [-a] file ...

## Why this exists alongside objdump

**The distinction is raw against normalised, not ELF against a.out.**

[`vax11-objdump`](../vax11-objdump/) reports *through* `src/common/vaxobj.h`,
which deliberately flattens the two a.out flavours into one model so the other
tools need not care which they have. That is the right default — and it is
exactly what you cannot use when the model itself is what you doubt.

So this prints the fields where they sit, with the values they hold. The clearest
case is the first four bytes of an a.out header, which are genuinely ambiguous:

    bytes 0-3 07 01 00 00
              as a 4-byte magic: 0407
              as 2-byte magic + a_stamp: 0407, 0x0000
    read as   a.out-bsd
    symbols divide by 12: yes

Both readings, then the conclusion, then **the test that produced it**. When
`a_stamp` is zero — as it is in 3BSD's own objects from 1979 — the stamp cannot
decide, and the symbol table's divisibility does. A tool that only announced its
answer would give you no way to check it.

GNU splits `readelf` from `objdump` because BFD's ELF support was historically
weak. That reason does not apply here, and splitting by *format* would be the
one place this project contradicted itself: every other tool spans personalities
behind one name. LLVM made the same call with `llvm-readobj`.

## What it shows that the normalised view hides

- **a.out** — both readings of the magic, `a_stamp`, the raw `n_type`/`n_other`/
  `n_desc` rather than `nm`'s single type letter, the `n_strx` index beside the
  name it resolves to, and relocation including the spare bit System III calls
  `r_offset`.
- **ELF** — `e_ident` byte by byte, `sh_link` and `sh_info`, `st_other` and
  `st_shndx`, and the program headers.
- **a.out has no section table.** The `-S` output says so, and shows the header's
  own fields laid out in file order instead of inventing sections to match ELF's
  shape.

    make check

Seven checks. The first two are the point: both readings must be printed, and
the deciding test must be reported with them.
