# vax11-strings — user guide

`vax11-strings` prints the runs of printable text in a VAX object file — or in
every object member of an archive — taking them from the sections that actually
hold strings rather than from the whole file. It reads the VAX object formats
this toolchain produces and meets (both a.out flavours and ELF), detects which
one it is looking at, and by default skips the parts of the file (symbol table,
string table, relocation) that are printable but are not *the program's*
strings. It runs on your host.

For how it works inside — the format detection, the region choice, the scan — see
the [design document](design.md).

---

## 1. Synopsis

```
vax11-strings [-adfo] [-n LEN] [-LEN] [-t d|o|x] file ...
```

Each `file` is a VAX object, an archive of them, or any other file (which is
scanned whole).

---

## 2. What comes out, and why the default is narrow

A string is a run of **`LEN` or more** printable characters (space through `~`,
plus tab); `LEN` defaults to 4. Each run prints on its own line.

The default does **not** scan the whole file. An object's **symbol table is a
dense block of printable names**, so a plain byte scan reports every function and
variable in the program as though the program *contained* it as a string — on a
small object the symbol names can outnumber the real strings several to one. So
the default reads the header and scans only what gets **loaded** — text and data
— skipping the symbol table, the string table, and the relocation.

`-a` turns that off and scans the whole file, which is the plain-scan behaviour
and is what you want when the header is damaged or the format is one this tool
does not recognise.

```
$ vax11-strings prog          # the program's own strings
hello, world
/etc/passwd
$ vax11-strings -a prog       # everything, symbol names included
hello, world
/etc/passwd
_main
_printf
environ
...
```

---

## 3. Options

| option | meaning |
|---|---|
| `-a` | scan the **whole file** — headers, symbol table and all |
| `-` | a bare dash means the same as `-a` (the original Berkeley spelling) |
| `-d` | only the **data** section (not text) |
| `-n LEN` | minimum run length (default 4) |
| `-LEN` | the same, written as a bare number — `-6` means `-n 6` |
| `-t d\|o\|x` | print each string's **offset**, in decimal, octal, or hex |
| `-o` | print the offset in **octal** — the same as `-t o` |
| `-f` | prefix each line with the file (and archive member) name |

`-f` prints `file: string`, or `file(member): string` for an archive member; with
`-t` (or `-o`) the offset comes between them: `file:    <off> string`. This is the
`strings(1)` format exactly — the filename only, never a section name.

---

## 4. What it reads

The object format is **detected**, never declared:

- **a.out**, both flavours — the pre-4.0 form (32V, 3BSD, System III) with 16-byte
  symbol entries carrying the name inline, and the 4.0-and-later form with 12-byte
  entries and a string table. The two disagree about *where the symbol table
  starts*, so the default region (text+data, which comes before it) is read from
  the header rather than guessed — a tool that guessed would scan into the
  symbols or stop short of the data.
- **ELF32-VAX** — the loaded sections are chosen by what the file *says* is loaded
  (`SHF_ALLOC`, and not `SHT_NOBITS`), which excludes `.symtab`/`.strtab` by rule
  rather than by name. A stripped ELF with no section headers falls back to the
  whole-file scan.
- **archives** — every format `vax11-ar` reads (old-vax, bsd-portable,
  bsd-extended, sysv-portable, sysv1). Each object member is scanned; `ranlib`'s
  symbol directory is skipped, since dumping it would be the same mistake as
  scanning a symbol table one level up.

On real VAX ELF binaries the output is **byte-identical to the host's own GNU
`strings`** — the default matches its `-d`, `-a` matches its `-a`, and the offset
and `-f` formats match too. It is checked that way in the test suite.

---

## 5. Exit status

- **0** — success (including files that turned out to have no strings).
- **2** — a usage error (unknown option, or no files given).

A file that cannot be opened is a per-file diagnostic on stderr; the run
continues to the next file.

---

## 6. Examples

```
vax11-strings prog                # the program's own strings
vax11-strings -a core             # everything, for a damaged or unknown file
vax11-strings -n 8 prog           # only runs of 8 or more
vax11-strings -t x prog           # each string with its hex offset
vax11-strings -f libc.a           # every member, each line tagged libc.a(x.o):
vax11-strings -d prog | grep /etc # data-section strings that look like paths
```

Continue to the [design document](design.md) for the format detection and the
region choice.
