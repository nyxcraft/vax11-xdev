# vax11-addr2line — user guide

`vax11-addr2line` turns a machine address into the **function** that contains it
and, where the object still carries the information, the **source file and line**.
It reads both a.out flavours and ELF32-VAX. It runs on your host.

For where each format keeps its debug information — and why the line number is
harder than the function — see the [design document](design.md).

---

## 1. Synopsis

```
vax11-addr2line [-e file] [-f] [-a] [-C] [addr ...]
```

Addresses may be given on the command line (hex `0x…`, or in the object's own
radix) or, with none, read one per line from standard input.

---

## 2. Options

| option | meaning |
|---|---|
| `-e file` | the object to consult (default `a.out`) |
| `-f` | print the **function** name as well as the line |
| `-a` | echo the **address** first |
| `-C` | accepted and ignored — nothing here is name-mangled |

With no options, only `file:line` is printed. `-a`, `-f`, and the `file:line`
come out in that order, matching `addr2line(1)`.

---

## 3. What it can tell you

**The function — always.** The enclosing function is the nearest text symbol at
or below the address, which needs no debug information at all: it works on a
stripped-of-debug object, on any of the formats, and it is why `-f` answers even
when the line does not. (For ELF this counts *any* symbol in an executable
section, not only `STT_FUNC` — so `_init` and `_fini`, which are hand-written and
untyped, are attributed correctly.)

**The line — where the object says one.** For **a.out** the line comes from the
stabs the symbol table carries. For **ELF** it comes from DWARF in `.debug_line`,
which this tool does not decode; when a file has that section it says so rather
than pretending there is no line, and otherwise reports `??:0`. (None of the
NetBSD material carries line information anyway — its debug data lives in separate
files named by `.gnu_debuglink`.)

```
$ vax11-addr2line -f -e prog 0x2f4
_lookup
resolver.c:88
```

---

## 4. Exit status

- **0** — success (an address with no known function/line prints `??`).
- **1** — the object could not be read, or is not a VAX object.
- **2** — a usage error.

---

## 5. Examples

```
vax11-addr2line -e prog 0x2f4              # file:line
vax11-addr2line -f -e prog 0x2f4           # function, then file:line
vax11-addr2line -f -a -e prog 0x2f4        # address, function, file:line
nm prog | awk '$2=="T"{print $1}' | vax11-addr2line -f -e prog   # every function
```

Continue to the [design document](design.md) for the symbol lookup and the stabs
line decoding.
