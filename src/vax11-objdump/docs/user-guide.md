# vax11-objdump — user guide

`vax11-objdump` shows what is inside a VAX object — the header, the segments or
sections, the symbol table, and the relocation — for both a.out flavours and for
ELF32-VAX, and for every member of an archive. It is the *normalised, friendly*
reader: it reports through the shared object model, so its symbol type letters
agree with `vax11-nm` and it names magics, section flags, and relocation types
rather than printing bare numbers. (For the raw, field-by-field view, use
`vax11-objread`.) It runs on your host.

For how it decides what to print for each format — and why it has no disassembler
of its own — see the [design document](design.md).

---

## 1. Synopsis

```
vax11-objdump [-a] [-f] [-h] [-t] [-r] [-d] [-x] file ...
```

A bare invocation (no flags) shows the header and the segments/sections. Each
`file` may be an object or an archive.

---

## 2. What each option shows

| option | shows |
|---|---|
| `-f` | the **file header** — a.out: the magic named (OMAGIC/NMAGIC/ZMAGIC), `a_stamp` (System III only), entry; ELF: type named, machine, entry |
| `-h` | the **segments** (a.out) or **sections** (ELF, with objdump's flag words) and their sizes |
| `-t` | the **symbol table**, with the same type letters `nm` prints |
| `-r` | the **relocation** — a.out records resolved to symbol names; ELF `RELA` records with the VAX type named and the symbol resolved |
| `-a` | **archive** member headers |
| `-d` | **disassemble** (a.out only — runs `vax11-das`) |
| `-x` | `-a -f -h -t -r` together |

Everything is **named, not numbered**: `0410 (NMAGIC, read-only text)`,
`.text … CODE`, `R_VAX_JMP_SLOT setvbuf`.

---

## 3. a.out and ELF, one tool

The object format is detected, and both are dumped:

- **a.out**, both flavours — the symbol table's *stride* (12 bytes with a string
  table, 16 with the names inline) is reported, because it is the difference
  between the flavours; and `a_stamp` is shown **only** for System III, because in
  a BSD header those two bytes are the top half of a 4-byte magic (showing a
  stamp there would report a field that does not exist).
- **ELF32-VAX** — the header, the sections with their flags, the symbol table, and
  the **relocation** — the last of which no other tool here prints. On real VAX
  ELF binaries the sections, symbols, and relocation match the host's own
  `readelf` (checked in the suite).

Relocation is always resolved to symbol names: a record printed as a bare ordinal
would be correct but useless, and one resolved to the *wrong* name is worse.

---

## 4. Disassembly (`-d`) is a.out only

`-d` disassembles by running `vax11-das` — there is exactly one decoder in this
toolchain, and objdump does not carry a second that could drift from it. That
decoder is a.out only, so `-d` on an ELF says so plainly rather than failing
obscurely. objdump finds `das` beside its own binary (the build-tree case);
`$VAX11_DAS` overrides, and `$PATH` is the last resort.

---

## 5. Exit status

- **0** — success.
- **2** — a usage error.

A file that is not a VAX object is reported and the run continues to the next.

---

## 6. Examples

```
vax11-objdump prog                 # header + segments/sections (the default)
vax11-objdump -x obj.o             # everything: header, segments, symbols, reloc
vax11-objdump -r prog              # relocation, resolved to symbol names
vax11-objdump -t -h prog(ELF)      # ELF symbols and sections
vax11-objdump -d obj.o             # disassemble (a.out, via vax11-das)
vax11-objdump -a libc.a            # archive member headers
```

Continue to the [design document](design.md) for the format detection, the ELF
relocation decode, and the single-decoder rule.
