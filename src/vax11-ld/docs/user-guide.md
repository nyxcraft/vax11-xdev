# vax11-ld — user guide

`vax11-ld` is the VAX-11 linker: it resolves symbols across objects and archives,
lays out the segments, applies relocations, and writes an executable (or a
relocatable object, or a shared library). It reads VAX a.out and ELF32-VAX, and
writes the target universe's native format. It runs on your host.

For how it works — the relocation trap, the native-format conversion, the dynamic
path — see the [design document](design.md).

---

## 1. Synopsis

```
vax11-ld [-o out] [-e sym] [-N|-n|-z] [-r] [-s] [-x|-X]
         [--universe=ERA | -u ERA] [--std=ERA]
         [-L dir] [-l lib] [-shared] [-soname name]
         [-dynamic-linker path] [-R name] file ...
```

Objects and archives are linked in order; `-o`'s target (default `a.out`) is the
result.

---

## 2. Options

| option | meaning |
|---|---|
| `-o out` | name the output (default `a.out`) |
| `-e sym` | entry point symbol |
| `-N` / `-n` / `-z` | output magic: `0407` OMAGIC / `0410` NMAGIC / `0413` ZMAGIC |
| `-r` | relocatable output — relink later (keeps relocations, renumbers symbols) |
| `-s` | strip the symbol table |
| `-x` / `-X` | discard local symbols (all / compiler-generated `L`) |
| `--universe=ERA` / `-u ERA` | the runtime era: stamp `__univ` and write ERA's native executable format |
| `--std=ERA` | the data-page rounding the **input** objects were assembled from |
| `-L dir` | add a directory to the library search path |
| `-l lib` | link `liblib.a` (or `.so`) from the search path |
| `-shared` | emit a shared object (`ET_DYN`) instead of an executable |
| `-soname name` | the shared object's own name (`DT_SONAME`) |
| `-dynamic-linker path` | the runtime interpreter (`PT_INTERP`) |
| `-R name` | record a `DT_NEEDED` without opening the library |

---

## 3. The universe

`--universe=ERA` (or the `VAX11_UNIVERSE` the `vax11-universe` command exports)
selects the target era. It does two things: it stamps `__univ` — the value the
one universal `vax11-libc` reads at run time to make that era's system calls —
and it writes the executable in that era's **native a.out format** (its magic,
data page, and symbol-table shape). So a `--universe=32v` link produces a real
32V `0410` binary from ordinary universal objects. Every era name and alias the
rest of the toolchain accepts works here (`vax11-universe --list`).

`--std=ERA` is separate: it tells ld the data-page rounding the **input** objects
carry (needed only when linking objects `vax11-as --std=` produced), not the
runtime era. NetBSD/OpenBSD have two native shapes by era: the pre-ELF eras
(`openbsd`, `netbsdaout`) get a real `MID_VAX`-tagged a.out (text at `0x1000`,
the header mapped in), and the ELF eras get ELF — which ld writes when the inputs
are ELF (`vax11-as -melf`).

---

## 4. Static and dynamic

Without `-shared`/`-l<sharedlib>`, ld produces a static executable. With a shared
library on the line (or `-shared` to *build* one), it produces a dynamic image: a
`.dynamic` section, a symbol hash, a `.got`/`.plt`, the VAX dynamic relocations,
and a `PT_INTERP` naming the runtime linker. See the design document for the
mechanism.

---

## 5. Exit status

Zero on a successful link. Non-zero on an unresolved symbol (which **stops** the
link rather than resolving to zero), a missing library, a mixed a.out+ELF link,
or a malformed input.

---

## 6. Examples

```
vax11-ld -o prog -e start crt0.o prog.o -L. -lc      # a static executable
vax11-ld --universe=bsd43 -o prog crt0.o prog.o -lc  # a native 4.3BSD binary
vax11-ld -r -o part.o a.o b.o                        # a relinkable object
vax11-ld -shared -soname libfoo.so.1 -o libfoo.so foo.o
vax11-ld -dynamic-linker /libexec/ld.elf_so -o prog crt0.o prog.o -lc
```

Continue to the [design document](design.md) for the three jobs, the pc-relative
trap, and the dynamic-linking path.
