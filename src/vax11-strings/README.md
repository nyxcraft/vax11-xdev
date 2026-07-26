# vax11-strings

Printable strings from a VAX object, taken from the sections that actually hold
them rather than from the whole file.

    vax11-strings [-a] [-d] [-f] [-n LEN] [-t d|o|x] file ...
      -a  scan the whole file, headers and symbol table included
      -d  only the data section
      -n  minimum run length (default 4)
      -t  print the offset in decimal, octal or hex
      -f  print the file, and archive member, on each line

## Why the format matters

A plain byte scan over an a.out file is mostly noise — and the noise is not
random. An object's **symbol table is a dense block of printable names**, so
scanning the whole file reports every function and variable in the program as
though it were a string the program contains. On a small object the symbol
names routinely outnumber the real strings.

So the default reads the header and scans only what gets loaded — text and data
— skipping the symbol table, the string table and the relocation. The test
suite pins exactly that: an object with a symbol called `_findmebysymbolname`
and two real strings must report **two** lines, and the symbol must not be one
of them; `-a` must then find it again.

Knowing the personality is not tidiness here. The two a.out flavours disagree
about where the symbol table starts — 12-byte entries with a string table, or
16-byte entries with the names inline — so a tool that guessed would either
scan into the symbols or stop short of the end of the data. Both are read from
`src/common/vaxobj.h`, and the suite converts an object to System III with
`vax11-objcopy` and checks the same result comes back.

`-a` keeps the old whole-file behaviour reachable, which is what you want when
the header is damaged or the format is one this tool does not know. ELF32 falls
back to it automatically rather than reporting nothing.

## Archives

Each member is scanned separately, and `-f` attributes every string to the
member that holds it. `ranlib`'s symbol directory is skipped — it is a list of
names by construction, and dumping it would be the same mistake as scanning a
symbol table, one level up.

    make check

Eight checks.
