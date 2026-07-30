# vax11-size — user guide

`vax11-size` reports the segment sizes of a VAX object file — how much code,
initialised data, and zero-filled data it holds — or of every object member of
an archive. It reads the VAX object formats this toolchain produces and meets
(both a.out flavours and ELF), detects which one it is looking at, and prints
the answer in either the Berkeley or the System V `size(1)` style. It runs on
your host.

For how it works inside — the format detection, where the numbers come from, the
System V section rule — see the [design document](design.md).

---

## 1. Synopsis

```
vax11-size [-A|-B] [-d|-o|-x] file ...
```

Each `file` is a VAX object or an archive of them.

---

## 2. The two reports

Berkeley `size` and System V `size` disagree about what the answer even looks
like, so both are provided under the flags the originals used.

### Berkeley (`-B`, the default)

One line per file: three numbers and their total.

```
   text    data     bss     dec     hex filename
   8192    1024    2048   11264    2c00 prog
```

- **text** — code (and read-only data);
- **data** — initialised writable data;
- **bss** — data that is zero at start-up and occupies no space in the file;
- **dec**, **hex** — the total (text+data+bss), in decimal and in hex.

With more than one file, each gets its own line under a single header.

### System V (`-A`)

One row per **section**, with its address, and a Total:

```
prog  :
section                  size         addr
.text                    8125         70232
.rodata                  1690         78368
.data                    32           146564
.bss                     2340         146596
.comment                 34           0
Total                    18043
```

The System V Total is the sum of **every** section listed — which, for ELF,
includes non-loaded sections such as `.comment` — so it can be larger than the
Berkeley total, which counts only text+data+bss. (See [design §3](design.md).)

---

## 3. Radix

The `size` fields print in decimal by default; one flag changes the radix:

| flag | radix |
|---|---|
| `-d` | decimal (the default) |
| `-o` | octal (a leading `0`) |
| `-x` | hexadecimal (a leading `0x`) |

In the Berkeley report the two total columns follow `size(1)`'s own rule: under
`-o` the fourth column is relabelled **oct** and the total prints in octal; under
`-x` and by default it stays **dec** (decimal). The fifth column is always the
total in hex.

---

## 4. What it reads

The object format is **detected**, never declared:

- **a.out**, both flavours — the pre-4.0 form (32V, 3BSD, System III) and the
  4.0-and-later BSD/Ultrix form. In an a.out object the three sizes are *fields*
  in the header (`a_text`, `a_data`, `a_bss`); nothing is summed.
- **ELF32-VAX** — the NetBSD and OpenBSD object world. ELF has no such fields, so
  the three numbers are **summed** over the section table by section flags (see
  [design §2](design.md)). A file with no section headers is reported, not shown
  as zeros.
- **archives** — every format `vax11-ar` reads (old-vax, bsd-portable,
  bsd-extended, sysv-portable, sysv1); each object member is reported, tagged
  `archive(member)`.

On real VAX ELF binaries the output is **byte-identical to the host's own GNU
`size`** (modulo column spacing) — it is checked that way in the test suite.

A file that is not a VAX object is reported and skipped, not misread.

---

## 5. Exit status

- **0** — success.
- **2** — a usage error (unknown option, or no files given).

A file that cannot be opened or is not an object is a per-file diagnostic on
stderr; the run continues to the next file.

---

## 6. Examples

```
vax11-size prog                   # Berkeley: text data bss dec hex
vax11-size -A prog                # System V: a row per section, with addresses
vax11-size -o prog                # sizes (and the octal total) in octal
vax11-size -A -x prog             # sections and addresses in hex
vax11-size libc.a                 # every member, one Berkeley line each
vax11-size *.o                    # many files under one header
```

Continue to the [design document](design.md) for the format detection and the
Berkeley-vs-System-V accounting.
