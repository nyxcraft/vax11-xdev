# vax11-size

Segment sizes, across the object personalities and in both report styles.

    vax11-size [-A|-B] [-d|-o|-x] file ...
      -B  Berkeley: one line per file, text/data/bss and a total (default)
      -A  System V: one row per section, with addresses
      -d -o -x  decimal, octal, hexadecimal

**Two personalities meet here, not one.** The *object* can be either a.out
flavour or ELF, which decides where the sizes come from — the header's own
`a_text`/`a_data`/`a_bss` *fields* for a.out, or *sums* over the section table by
flag for ELF. The *report* has its own split: Berkeley `size` prints three
numbers and a total, System V `size` a row per section — both under the flags the
originals used. On real VAX ELF files the output is identical to the host's own
GNU `size` (modulo column spacing), in both reports and every radix.

## Documentation

- **[User guide](docs/user-guide.md)** — the two reports and their layout, the
  radix flags, what it reads, and examples.
- **[Design](docs/design.md)** — the object-format × report-style split, where
  the numbers come from in each format, the System V section rule (why its Total
  can exceed text+data+bss), the Berkeley radix handling, and how it is tested.

## Build and test

    make          # builds ../../bin/vax11-size
    make check    # 14 checks: both a.out personalities, all four archive
                  # layouts, and ELF cross-checked against the host size in
                  # both reports across every radix

Format detection and the a.out header fields come from the shared
`../common/vaxobj.h` reader; the ELF section accounting and the two reports live
in `size.c`.
