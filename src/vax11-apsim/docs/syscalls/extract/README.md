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
| `imdread.py` | ImageDisk `.IMD`, into logical sector order | the Ultrix-32M 1.2 RX50 floppies |
| `rx50tar.py` | the multi-volume tar on those floppies, de-interleaved | the same |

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

## The RX50 floppies

`rx50tar.py` exists because a raw RX50 image is not in logical order. Ultrix's
driver lays blocks down **2:1 interleaved with a 2-sector track-to-track skew**:

    start = (2*track + base) mod 10
    then  start, +2, +4, +6, +8   (mod 10)
    then  start+1, +3, +5, +7, +9 (mod 10)

Concatenating the sectors as they sit gives a tar that parses two members and
stops, which looks like a corrupt image rather than a mis-ordered one. `base` is
searched per disk, since a volume does not always begin on the same sector.

The mapping was not guessed at — it was checked against
`./usr/include/syscall.h`, whose `#define SYS_x N` lines put themselves in
ascending order and so verify the ordering independently. Under the correct
mapping that file reassembles to exactly the 6260 bytes its tar header declares,
as coherent C from the copyright block to the last define.

Note the `.IMD` files carry sector IDs 1..10 in order, so `imdread.py` confirms
the images are faithful and the scrambling is the driver's, not the media's.
