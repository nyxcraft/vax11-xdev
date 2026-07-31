# vax11-das — user guide

`vax11-das` is the VAX-11 disassembler — the inverse of `vax11-as`. It reads a
VAX a.out object, linked executable, or archive and prints the instructions
back, labelling functions, data, and branch/call targets from the symbol table.
It decodes through the same instruction tables the assembler encodes from, so
the two agree on the whole ISA. It runs on your host.

For the input shapes, the round-trip property, and the era symbol-table formats,
see the [design document](design.md).

---

## 1. Synopsis

```
vax11-das [-a] [-p] [-O] file
```

`file` is a bare object (`.o`), a linked `a.out`, an archive (`.a`), or an
ELF32-VAX object/executable.

---

## 2. Options

| option | meaning |
|---|---|
| *(none)* | a listing: address, bytes, and disassembly, with symbols as labels |
| `-a` | emit **reassemblable** assembly — `as` can turn it back into the object |
| `-p` | write every listing to **stdout** (instead of per-object `.dis` files) |
| `-O` | objdump-style formatting (`address:` columns, `<sym>:` headers) |

By default a single listing (a bare object, or an `a.out` with no per-object
boundaries) goes to stdout; when there are several to separate — a linked `a.out`
split by its `N_FN` file symbols, or the members of an archive — each is written
to its own `<stem>.<object>.dis` file. `-p` overrides that and sends them all to
stdout.

---

## 3. What it reads

- a **bare object** — one listing;
- a **linked `a.out`** — split back into per-object listings by the `N_FN`
  file-name symbols the linker left behind;
- an **archive** — each member disassembled in turn, in either the modern
  `!<arch>` form or the pre-4.0 32V/3BSD binary form.

It reads **both** era symbol-table formats — the pre-4.0 16-byte inline-name
nlist and the 4.0BSD+ string-table nlist — so it disassembles the native output
of every universe `vax11-ld` targets. It also reads **ELF32-VAX** (the
`vax11-as -melf` output and `vax11-ld`'s ELF for the NetBSD/OpenBSD universes):
a relocatable object comes out fully symbolised, a linked stripped image is
disassembled past its ELF-header preamble (see the design document).

---

## 4. The round-trip

`das -a` produces assembly that `vax11-as` reassembles into the **same object,
byte for byte** — the disassembler is a faithful inverse. This is useful for
inspecting, patching, and re-building an object you only have in binary form.

```
vax11-das -a foo.o > foo.s        # recover reassemblable source
vax11-as -o foo2.o foo.s          # foo2.o is byte-identical to foo.o
```

---

## 5. Exit status

Zero on success; non-zero on a usage error or a file it cannot read.

---

## 6. Examples

```
vax11-das foo.o                   # a listing to stdout
vax11-das -a foo.o > foo.s        # reassemblable source
vax11-das -p prog                 # a linked a.out, all objects to stdout
vax11-das libc.a                  # each member to libc.a.<member>.dis
vax11-das -O foo.o                # objdump-style formatting
```

Continue to the [design document](design.md) for the three input shapes, the
two symbol-table formats, and the round-trip guarantee.
