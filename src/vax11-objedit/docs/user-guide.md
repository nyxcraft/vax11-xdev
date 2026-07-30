# vax11-objedit — user guide

`vax11-objedit` changes individual header fields of a VAX object **in place** —
in whichever personality the file is, a.out (either flavour) or ELF32-VAX. It is
the `elfedit` of this toolchain, and the editing companion to `vax11-objread`:
that one shows a header, this one pokes it. It runs on your host.

Its defining rule: it only makes edits that are genuinely *one field* — the byte
is in a known place, nothing else in the file is computed from it, and writing a
new value leaves the file consistent. An edit that would move bytes, or corrupt
another field, is refused rather than half-done. For *why* that line falls where
it does, see the [design document](design.md).

---

## 1. Synopsis

```
vax11-objedit [--entry N] [--magic N] [--stamp N]
              [--machine N] [--type N] [--osabi N] file ...
vax11-objedit --show file ...
```

`N` is parsed in C notation (`0x…` hex, `0…` octal, decimal). Each `file` is
edited in place; its size never changes.

---

## 2. What each option sets

| option | field | applies to |
|---|---|---|
| `--entry N` | the entry point (`a_entry` / `e_entry`) | a.out **and** ELF |
| `--magic N` | the a.out magic (`0407`/`0410`/`0413`) | a.out |
| `--stamp N` | `a_stamp` | **System III** a.out only |
| `--machine N` | `e_machine` | ELF |
| `--type N` | `e_type` | ELF |
| `--osabi N` | the ELF OS/ABI byte | ELF |
| `--show` | print the header's key fields (read-only) | a.out and ELF |

Several options may be combined in one run; each applicable one is applied.

---

## 3. What it refuses, and why

The refusals are the point of the tool — they are the edits that *look* like a
field poke but are not:

- **`--magic` to or from `0413`** is refused. A `0413` (demand-paged) object
  begins its text at file offset **1024**, where `0407`/`0410` begin it at 32, so
  changing that magic would move every byte after the header. Writing just the
  field would leave a header describing one layout and contents in the other —
  and the result still passes every validity check and disassembles as rubbish.
  Converting properly means rewriting the file, which is `vax11-objcopy`'s job.
  (`0407 ↔ 0410` *is* allowed — both start text at 32, so it is truly one field.)
- **`--stamp` on a BSD object** is refused. `a_stamp` is a System III field; in a
  BSD header those two bytes are the *top half of the magic*, so writing a stamp
  there would silently corrupt it.
- **A field that does not belong to the file's format** — `--machine`/`--type`/
  `--osabi` on an a.out, or `--magic`/`--stamp` on an ELF — is reported and
  skipped, and makes the exit status **nonzero** (a requested edit that did not
  happen is not a success). Any *applicable* edits in the same run are still done.

---

## 4. `--show` is read-only

`--show` only reads, so it opens the file without write permission and works on a
file you cannot write — a system binary, or a read-only object. It prints the
format and the key fields:

```
prog: elf32-vax
  e_type 2  e_machine 75  e_osabi 0  e_entry 0x00011258

obj.o: a.out-bsd
  a_magic 0407  a_stamp 0x0000  a_entry 0x00000000  text at 32
```

---

## 5. Exit status

- **0** — every requested edit applied (or `--show` succeeded).
- **1** — a refused edit (a `0413` magic change, `a_stamp` on BSD, an unreadable
  file), or a field that did not apply to the file's format.
- **2** — a usage error.

---

## 6. Examples

```
vax11-objedit --show prog                 # inspect the header (no write needed)
vax11-objedit --entry 0x400 prog          # set the entry point (a.out or ELF)
vax11-objedit --magic 0410 obj.o          # 0407 -> 0410 (allowed; text stays at 32)
vax11-objedit --type 3 --osabi 0 lib.so   # mark an ELF as ET_DYN, SysV ABI
vax11-objedit --stamp 0x1 sys3.o          # set a_stamp on a System III object
```

Continue to the [design document](design.md) for which fields are safe pokes and
which are refused.
