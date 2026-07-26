# Getting the distributions back

The vendor trees are not committed (see the note in the parent directory), so
these are what turns a downloaded image back into files `collect.py` can read.
Each was written against the format's own documentation or the distribution's
own headers, because nothing on a modern host reads them:

| tool | reads | used for |
|---|---|---|
| `taptool.py` | SIMH `.tap` — 4-byte LE length, data, length again; 0 is a tape mark | the Ultrix 1.0, 2.0 and 3.0 tapes |
| `dumpread.py` | 4.2BSD `dump(8)`, from the distribution's own `<dumprestor.h>` | Ultrix 1.0's root filesystem, which is a dump inside the tape |
| `ffs.py` | 4.2BSD FFS, read-only | `Ultrix_VAX_4.5.img`; WSL2 has no UFS support |

Typical run, Ultrix 3.0:

    python3 taptool.py Ultrix-32_3.0_supp.tap list      # what is on the tape
    python3 taptool.py Ultrix-32_3.0_supp.tap dump u30tap
    gzip -dc u30tap/f04.bin | tar -xf - -C r30           # setld subsets are compress(1)

Ultrix 1.0 needs the extra step, because `/bin` and `/etc` are not in either
tar — they are inside a dump image:

    python3 dumpread.py u10tap/f02.bin list              # confirm it is the root fs
    python3 dumpread.py u10tap/f02.bin r10

`.tap` files hold several logical files separated by tape marks; `list` reports
each one's size and guesses its type, which is how the tar members and the dump
images were told apart in the first place.
