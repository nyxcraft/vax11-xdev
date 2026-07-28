# The 32V "pftn garble": a `toreg` out-of-bounds read

When the native 32V C compiler (`ccom`) is cross-built by *this* toolchain and
run under `apsim` to compile the compiler's own `pftn.c`, two instructions come
out with their opcode dropped:

```
_upoff:   movl 8(ap),r11        _oalloc:  movl 4(ap),r11
          <blank>                         <blank>
          12(ap),r10                      8(ap),r10          <- opcode "movl" gone
          movl (r10),r9                   ...
```

The blank line + orphaned operand is invalid assembly, so the `.s` will not
assemble -- which is why it looked, for a long time, like a fatal defect in the
bootstrap. It is not. This documents the root cause, why it only appears in our
build, why nothing caught it, when Berkeley fixed it, and how to reproduce every
step.

**One-line summary:** 32V's `toreg()` reads off the end of a table because its
`-1` sentinel is compared as `unsigned`; the errant read lands on adjacent
compiler data, and on *our* build's memory layout that data happens to look like
a matching table entry, so `toreg` returns a pointer to a `"\n"` instead of
`"movl"`. It is a latent bug in 32V's own source, dormant on real 32V and 3BSD,
fixed in 4.3BSD-Tahoe.

## Root cause: `toreg` scans past its table

`cmd/pcc/code.c` maps a type to the register-load opcode:

```c
struct type_move { TWORD fromtype; char tostrng[8]; } toreg_strs[] = {
    CHAR,"cvtbl", SHORT,"cvtwl", INT,"movl", ... UNSIGNED,"movl", ULONG,"movl",
    -1, ""            /* sentinel */
};
char *toreg(type) TWORD type; {
    struct type_move *p;
    for ( p=toreg_strs; p->fromtype > 0; p++)     /* <-- BUG */
        if (p->fromtype == type) return(p->tostrng);
    return("movl");   /* not in table -> a pointer type -> "movl" */
}
```

`TWORD` is `typedef unsigned int` (`cmd/mip/manifest`). So the sentinel's
`fromtype` is `(unsigned)-1 == 0xffffffff`, and `p->fromtype > 0` is **always
true** -- the loop never stops at the terminator. (pcc compiles `unsigned > 0`
as `!= 0`: `tstl *p; beql fallthrough`, i.e. it stops only on a *zero* word.)

For a type not in the table -- a pointer, e.g. the `register *poff` parameter of
`_upoff`/`_oalloc` (`TWORD` value `20`) -- the loop runs **past** `toreg_strs`,
12 bytes at a time, comparing whatever is there to `type`, until it hits either:

- a **zero** word -> loop exits -> falls through to `return("movl")` (harmless), or
- a word **equal to `type`** -> false match -> `return(p->tostrng)` = a pointer
  into garbage.

In our cross-built `ccom`, `toreg_strs` is at vaddr `0x13398`; the scan crosses
`_ioptab`, `_rnames`, `_rstatus` and reaches a stride-aligned `0x14`(=20) inside
`_respref` at `0x138a8` (exactly `108 * 12` bytes in) **before** any zero word.
`toreg` returns `0x138ac`, whose bytes are `0a 00` -- so `%s` prints `"\n"`, and
the prologue `printf("\t%s\t%d(ap),r%d\n", toreg(...), ...)` emits `\t\n\t12(ap),r10`.

The dropped opcode is always the **second** (pointer) register-parameter load:
the *int* parameter (`r11`) gets its `"movl"` from the real table entry and is
fine; the *pointer* parameter (`r10`) is the one that runs off the table.

## Why it only shows up in our build

It is an out-of-bounds read: its result is whatever memory happens to sit past
the array, which differs completely between two differently-compiled binaries.

- **Our cross-built ccom** (0407 OMAGIC, `text 65256 / data 22392`, built by
  `vax11-pcc` with no `c2` pass): a `20` sits stride-aligned before a zero word
  -> garble.
- **Real 32V ccom** (0410 NMAGIC, stripped, `text 68508 / data 10924`, built by
  native pcc): the scan hits a zero word first -> falls through to `"movl"` ->
  clean. **Verified by running the actual tape binary** (see below).
- **3BSD ccom**: `toreg` and the whole stdio path are byte-identical to 32V's;
  it is dormant for the same layout reason (the `code.c` diffs -- `STABDOT`,
  `ASSTRINGS`, the `jbr`/label prologue -- shift the data).
- Relinking the *unpatched* buggy `code.o` in a **different object order** also
  produces 0 dropped opcodes. Same bug, different layout, clean.

This is why 32V self-hosted and users never saw it: a garbled `pftn.s` would not
assemble, so a self-hosting system whose `ccom` garbled could not have rebuilt
its own compiler. Its native layout was necessarily benign.

Our cross tools are not at fault: `vax11-pcc` compiles `pftn.c` correctly (it is
a different, fixed compiler with no such bug), and `apsim` faithfully executes
the runaway loop (traced instruction by instruction -- `toreg`, `locc`, `strout`
all execute exactly per the VAX spec; `toreg` returning `0x138ac` was confirmed
live). See [[libc-universe-runtime-dispatch]] for the "our libc is stage-1 only"
staging context.

## Why nothing catches it

Neither the VAX MMU nor apsim can catch this class of bug, because the errant
reads touch **mapped, initialized** memory (the compiler's other tables). The
MMU faults only on unmapped access or a write to read-only memory; a *read* of a
valid page always succeeds. At the machine level a pointer into the wrong array
is identical to a pointer into the right one -- the bound is a C-level fact that
does not survive compilation. apsim's `MemChk` wild-pointer guard only trips on
the first touch of *never-mapped* memory, which this is not.

The three possible outcomes of the unbounded scan -- fall through to `"movl"`
(clean), false match (garble), or run off the end into unmapped memory
(SIGSEGV) -- are all "correct" hardware behavior. Only a source fix, or a
bounds-checking tool that VAX Unix never had, catches it.

(An `APSIM_BOUNDS` diagnostic *could* detect it on a non-stripped image by
deriving each data symbol's extent from the next symbol's address and warning
when a load lands past a symbol during a scan. Not built; noted as a future
companion to `MemChk`.)

## When it was fixed

The loop guard across the releases on disk:

| release | `toreg_strs` sentinel | loop guard | |
|---|---|---|---|
| 32V, 3BSD, 4.1BSD, 4.2BSD | `-1, ""` | `p->fromtype > 0` | buggy |
| 4.3BSD-Tahoe, 4.3-Reno, Quasijarus | `0, ""` | `p->fromtype != 0` | fixed |

The fix (4.3BSD-Tahoe, 1988) changes the sentinel `-1`->`0` *and* the guard
`>0`->`!=0`. The sentinel change is the functional one; the guard change is
cosmetic (`unsigned > 0` and `!= 0` compile identically). The bug survived four
releases and ~a decade precisely because it is silent OOB behavior.

## Reproduce it

Detector for the garble (a dropped opcode leaves an orphaned operand line):

```sh
grep -cE '^\t[-0-9]*\([ar]p?[0-9]*\),r[0-9]+$' out.s     # 0 = clean, 2 = garbled
# or simply: does vax11-as accept it?  A dropped opcode makes it un-assemblable.
```

### Pull the real 32V `ccom` off the install tape

Tape: `bsd42/Install tapes/32v/32v.tap.bz2` (SourceForge). It is a SIMH tape
image: records are `[u32 len][data, even-padded][u32 len]`, `len==0` is a file
mark. Three files: boot, **root fs**, `/usr` fs.

```sh
# carve tape file 1 (the root filesystem) into a raw image
python3 - <<'EOF'
import struct
d=open('32v.tap','rb').read(); off=0; f=0; out=bytearray()
while off < len(d)-4:
    (n,)=struct.unpack('<I', d[off:off+4]); off+=4
    if n==0: f+=1; continue
    if n==0xffffffff: break
    if f==1: out += d[off:off+n]
    off += n + (n&1) + 4
open('root.img','wb').write(out)
EOF
# 32V's root is a little-endian V7 filesystem; ~/s5fs reads it
~/s5fs/bin/s5fs get -A le -B 512 root.img /lib/ccom ccom32v
```

Run it (it takes file arguments, not stdin/stdout):

```sh
mkdir root && cp ccom32v root/ccom && cp pftn.i root/
VAX11_UNIVERSE=v7 APSIM_ROOT=$PWD/root vax11-apsim ccom32v pftn.i out.s
# -> out.s clean, 0 dropped opcodes.  Our own s2/ccom on the same input -> 2 dropped.
```

### Prove the fix

Source: patch `cmd/pcc/code.c` -- `toreg_strs` sentinel `-1, ""` -> `0, ""`
(and `p->fromtype > 0` -> `!= 0`) -- and rebuild `code.o`. Equivalently, since
the fix is a single data word, patch the built binary: the sentinel is the
`fromtype` of `toreg_strs[10]`, at vaddr `toreg_strs + 120`. In our s2/ccom that
is file offset `0x13430`:

```sh
python3 -c "import struct; d=bytearray(open('ccom','rb').read()); \
  d[0x13430:0x13434]=struct.pack('<I',0); open('ccom','wb').write(d)"
```

Result on the *actual garbling* binary: `57153 B / 2 dropped` -> `57159 B / 0
dropped`; the output diff is exactly the two `movl`s restored, and `cmp` shows
the patch changed only those 4 bytes.

## Takeaway

The long-parked "stage-3 pftn garble" is a genuine latent bug in **32V's own
`toreg`** (an unsigned comparison against a `-1` sentinel), not in our
`pcc`/`as`/`ld`/libc and not in apsim. It manifests only because our cross build
lays the compiler's data tables out differently than native 32V did, and it is
invisible to hardware and to the emulator because it is undefined behavior at the
C level. Berkeley fixed it in 4.3-Tahoe. Expect more of these latent K&R
out-of-bounds bugs when cross-building historical compilers whose object layout
we do not reproduce byte-for-byte.
