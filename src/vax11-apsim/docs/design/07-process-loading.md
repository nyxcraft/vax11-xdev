# 07 — Process loading and startup

This chapter follows a guest program from the host command line to its first
emulated VAX instruction: how `main()` parses options and environment, how an
image file (`a.out` or ELF) is decoded into the guest address space, how the
initial guest stack is built so a genuine `crt0` finds its `argc`, `argv`,
`envp` (and, for NetBSD, its `auxv` and `ps_strings`), and how the same
machinery is reused in place for `execve`. It closes with the era/universe
auto-detection scan that decides *which* guest ABI a bare `a.out` runs under.

The code is almost entirely in `apsim_load.c` (loading and stack construction),
`apsim.c` (`main`), and `apsim_io.c:do_execve` (in-process re-exec). It assumes
[00 — Overview](00-overview.md). Memory accessors (`wb`, `w32`, `guest_write`,
the page table, `Brk`) are [01](01-guest-machine.md); the syscall coordinator
`do_execve` returns through is [04](04-syscalls.md); the multithreaded-`fork`
interaction is [06](06-lwp-gil-threads.md).

---

## 1. The startup sequence in `main`

`apsim.c:main` is short and strictly ordered. Each step depends on state the
previous ones established, so the order below is the contract, not an accident.

### 1.1 Option parsing

```
apsim [-s] [-t] program [args...]
```

The leading-dash loop (`argv[ai][0]=='-' && argv[ai][1]`) recognises exactly two
flags and stops at the first non-flag (or bare `-`):

| flag | global | effect |
|---|---|---|
| `-s` | `TraceSys` | trace each **syscall** (entry and result) |
| `-t` | `Trace` | trace each **instruction** |

`ai` ends up indexing the guest program name; everything from `argv[ai]` onward
is the guest's own argument vector. If `ai >= argc` after the loop, `main`
prints the usage line and exits 1.

### 1.2 The `APSIM_*` environment variables

apsim takes no other command-line configuration; every remaining knob is an
environment variable read once, here, in this order:

| variable | global(s) | meaning |
|---|---|---|
| `APSIM_ROOT` | `Root` | host directory that guest absolute paths resolve under ([08](08-io-filesystem.md)) |
| `APSIM_DBG` | `Dbg` | loader/diagnostic verbosity; a non-numeric value still forces `Dbg=1` |
| `APSIM_WATCH` | `g_watch` | 32-bit guest VA; writes into `[g_watch, g_watch+4)` are reported |
| `APSIM_UID` / `APSIM_GID` | `Guid` / `Ggid` | guest credentials (default `1`/`1`), reported by `getuid`/`getgid` and seeded into the NetBSD auxv |
| `VAX11_UNIVERSE` | `KernAuto`, `Knetbsd`, `ForceNetbsd`, `Ksys3`, `Ksvr2`, `Kern` | emulated-kernel **era**, which selects the syscall ABI and struct layouts (§1.3) |
| `APSIM_DIRFMT` | `DirfmtExplicit`, `Dir42` | force the directory on-disk format independent of the era ([08](08-io-filesystem.md)) |
| `APSIM_NET` | `Gnet` | opt-in: enable BSD sockets |
| `APSIM_PTRACE` | `Gptrace` | opt-in: enable the cooperative ptrace channel ([09](09-ptrace.md)) |
| `APSIM_LWPDBG` | `LwpDbg` | opt-in: trace LWP/fork lifecycle ([06](06-lwp-gil-threads.md)) |
| `APSIM_OPCOV` | `OpcovPath` | opt-in: append opcode-execution coverage to this file at exit (registers `opcov_dump` via `atexit`) |
| `APSIM_ENV` | (local `defenv`) | the guest's environment strings, `|`-separated (§1.5) |
| `APSIM_TRACEDIR` | (read by `trace_reopen`) | redirect `-s`/`-t` output to `<dir>/trace.<pid>` |

`APSIM_TRACEDIR` is *not* read in `main` directly; it is consumed by
`trace_reopen` (`apsim_core.c`), which `main` calls at §1.4 and which each
forked child re-runs so a process tree yields one trace file per PID instead of
interleaving on `stderr`.

### 1.3 Era selection from `VAX11_UNIVERSE`

`VAX11_UNIVERSE` chooses which guest universe the syscall/struct layer presents
([04](04-syscalls.md)). `apsim.c` resolves it against `../common/universes.tsv`
— the single source of truth (projected into `universe.h`) — first by canonical
name, then by the table's aliases (`4.2bsd`, `reno`, `netbsd10`, `obsd`, …),
setting `Kern` and the one personality flag the table records. Only an
unrecognized value falls through to lenient substring matching (which is how a
version-suffixed spelling like `openbsd-5.4` still lands). The full universe →
flag mapping is [04 §3.1](04-syscalls.md); in outline:

| `VAX11_UNIVERSE` | globals set | universe |
|---|---|---|
| unset, or contains `auto` | `KernAuto = 1` | auto-detect per loaded image (§6) |
| `32v`/`3bsd`/`bsd40..41c` | `Kern = 7/30/41` | pre-4.2 BSD lineage |
| `bsd42`/`bsd43`/`ultrix` | `Kern = 42/43` (`Kultrix`) | 4.2/4.3BSD; Ultrix |
| `net2`/`bsd43reno` | `Knet2 = 1` | 4.3-Reno / Net-2 |
| `bsd44`/`…lite1/2` | `K44 = 1` (`K44lite2`) | 4.4BSD |
| `netbsd[aout|15elf]` | `Knetbsd = 1`, `ForceNetbsd = 1` | NetBSD/VAX (forced even for an a.out) |
| `openbsd[elf]` / `openbsd64` | `Kopenbsd` (`+Kobsd64`) | OpenBSD/VAX 2.7-5.4 / 5.5-5.8 |
| `v8`/`v9`/`v10` | `Kv8 = 1` | Research UNIX 8-10 |
| `svr2` / `sys3` | `Ksys3` (`+Ksvr2`) | System III / System V R2 |

`Kern` defaults to `41` (defined in `apsim_io.c`), `Guid`/`Ggid` to `1`
(`apsim_signal.c`); the personality flags, `KernAuto`, `ForceNetbsd`, `Dir42`,
`Dir44`, `DirfmtExplicit` default to `0`.

Directory format then follows: if `APSIM_DIRFMT` is set, `DirfmtExplicit = 1`
and `Dir42` is derived from it; otherwise `Dir42 = (Kern >= 42) || Kopenbsd` and
`Dir44 = K44 || Knet2 || Knetbsd || Kopenbsd` ([08 §1](08-io-filesystem.md)).
Under `KernAuto` the era is only a provisional default — the per-image scan (§6)
refines `Kern` and `Dir42` at load time.

### 1.4 Subsystem initialisation, then the image

With configuration resolved, `main` brings up the subsystems in dependency
order and only then touches the program file:

1. `install_signal_handlers()` — host catchers for the async signals apsim
   forwards to the guest ([05](05-signals.md)). Installed **before** the guest
   runs so an early `alarm()` or delivered signal has somewhere to land.
2. `pt_init_tracer_state()` — initialise the cooperative ptrace channel's
   bookkeeping ([09](09-ptrace.md)).
3. `lwp_main_init()` — declare the running host thread to be **guest LWP 1**,
   so the scheduler and GIL have a valid `Cur`/`Lwp[0]` before any thread can be
   created ([06](06-lwp-gil-threads.md)).
4. `Progname = argv[ai]`.
5. `core_init()` — builds `Optab`, the operand-signature table, by calling
   `initoptab()` (the assembler's own instruction tables; [00](00-overview.md)).
   This must precede execution but has no dependency on the image.
6. `trace_reopen()` — apply `APSIM_TRACEDIR` if set (§1.2).
7. `entry = load_image(argv[ai])` — decode and map the program (§2–§3). The
   return value is the **ready-to-run PC**: the a.out entry-mask skip and the
   ELF `+2` convention are already applied inside `load_image` (§2.4).

### 1.5 The guest environment

The guest's environment is *not* inherited from the host. `main` builds a small
`defenv[8]`:

- If `APSIM_ENV` is set, it is copied into a static 1 KB buffer and split on
  `|` with `strtok`, up to 7 entries.
- Otherwise a minimal default: `HOME=/`, `PATH=/bin:/usr/bin`, `TERM=dumb`.

This deliberate isolation keeps host-specific variables out of the guest, which
matters because the guest's `getenv` reads these strings off its own stack.

### 1.6 Stack, registers, GIL, run

```c
sp = Knetbsd ? setup_stack_nb(argc - ai, argv + ai, genv)
             : setup_stack(argc - ai, argv + ai, genv);
R[SP] = sp; R[FP] = sp; R[AP] = sp;
R[PC] = entry;                 /* load_image already applied the entry skip */
if (Knetbsd) { R[9] = NB_ps_strings; R[7] = 0; }
gil_take();
exec();
```

- The guest argument vector is `argv + ai` with count `argc - ai`, so `argv[0]`
  is the guest program name — exactly what a real kernel's `exec` passes.
- The BSD path (`setup_stack`) vs the NetBSD path (`setup_stack_nb`) is chosen by
  `Knetbsd`, which the loader has set by now (ELF ⇒ NetBSD; a.out ⇒ BSD unless
  `ForceNetbsd`). `R[SP]/R[FP]/R[AP]` all start at the returned SP, the guest VA
  of the on-stack `argc` word.
- **NetBSD extra register seeding**: `crt0 __start` is entered with
  `r9 = &ps_strings` and `r7 = cleanup` (`0` here — no atexit cleanup for a fresh
  process). `NB_ps_strings` is the guest VA of the `ps_strings` struct
  `setup_stack_nb` planted (§4.2).
- `gil_take()` makes LWP 1 the GIL holder — the ticket to interpret guest code
  ([06](06-lwp-gil-threads.md)) — and `exec()` enters the instruction loop at
  `R[PC]`.

---

## 2. `a.out` loading — `load_aout`

### 2.1 The header

The 32-byte `struct exec` (`../common/a.out.h`) is the layout every VAX Unix
from V7 onward used. `load_aout` reads all eight little-endian 32-bit fields by
hand — not `fread` of the struct — to stay endian-explicit on an LP64 host:

| field | a.out.h name | used by loader |
|---|---|---|
| magic | `a_magic` | selects the layout (below); validated |
| text size | `a_text` | bytes of text, loaded at VA 0 |
| data size | `a_data` | bytes of initialised data |
| bss size | `a_bss` | zero-fill length (not stored on disk) |
| syms | `a_syms` | ignored (`(void)syms`) |
| entry | `a_entry` | entry PC (before the `+2` mask skip) |
| trsize | `a_trsize` | text-relocation size, ignored |
| drsize | `a_drsize` | data-relocation size, ignored |

apsim runs fully-linked executables, so the relocation and symbol sizes are
read only to be discarded.

### 2.2 The three magic numbers

```
#define OMAGIC 0407   /* old impure format   — writable text        */
#define NMAGIC 0410   /* pure format         — read-only text        */
#define ZMAGIC 0413   /* demand-load format  — page-aligned          */
```

Any other value is fatal (`not a VAX a.out (magic 0%o)`). The magic decides two
things: the file offset at which text begins, and the virtual address at which
data begins.

| magic | name | text VA | on-disk text offset (`N_TXTOFF`) | data VA | rationale |
|---|---|---|---|---|---|
| `0407` | OMAGIC | `0` | `32` (just past the header) | `text` (immediately after text, no gap) | impure: text and data share pages, both writable |
| `0410` | NMAGIC | `0` | `32` | `round(text, 512)` | pure: text is a whole number of 512-byte pages so it can be read-only/shared |
| `0413` | ZMAGIC | `0` | `1024` | `round(text, 512)` | demand-paged: page 0 of the file is a padded header page; text/data are page-aligned on disk for `mmap` |

Two subtleties in `load_aout` are worth stating precisely:

- **Text always maps at VA 0.** The loop `for (i=0;i<text;i++) wb(0+i, buf[i])`
  writes text starting at guest address 0. There is no separate text base per
  magic — only the data VA and the on-disk offset differ.
- **Data VA rounds to 512, not the host page size.** The code first computes a
  host-`PGSZ`-rounded `datava`, then *immediately overwrites it* with the
  512-byte-rounded value:

  ```c
  uint32_t datava = (magic == OMAGIC) ? text : ((text + PGSZ  - 1) & ~(PGSZ - 1));
  /* 4.1 rounds to NBPG=512, not host PGSZ; data VA = round(text,512) */
  datava        = (magic == OMAGIC) ? text : ((text +  511) & ~511u);
  ```

  The first assignment is dead — the effective rule is `OMAGIC ⇒ datava = text`,
  else `datava = round(text, 512)`. This matters because the guest's own idea of
  where data begins (used by `crt0`, the linker's layout, and `sbrk`) is fixed
  by the historical `NBPG = 512` VAX page, not by the emulator's internal 4 KB
  page table. Getting this wrong would land initialised data at the wrong VA.

`toff` (the on-disk text offset) is `1024` for ZMAGIC and `32` otherwise —
exactly `N_TXTOFF` from `a.out.h`. Text and data are read as one contiguous
`need = a_text + a_data` blob starting at `toff`, then split at VA 0 and
`datava`.

### 2.3 bss is free

`a_bss` bytes of uninitialised data follow the initialised data. **The loader
never writes them.** Guest pages are allocated with `xcalloc(PGSZ, 1)`
([01](01-guest-machine.md)), so any unwritten page reads back as zero; bss is
just an accounting extension of the break:

```c
Brk = datava + data + bss;
```

The initial break sits at the end of bss; the guest's `sbrk`/`brk` grows from
there, and every fresh page it touches is zero on first read at no cost.

### 2.4 The entry-mask skip

VAX procedures begin with a two-byte *register save mask* (the registers
`calls`/`callg` preserve). An executable's entry point is such a procedure, so
the mask word occupies the first two bytes at `a_entry`, and execution must
begin at the first *instruction*, two bytes in. `load_aout` returns the raw
`a_entry`; the `+2` is applied one level up in `load_image`
(`return load_aout(path) + 2`), so both callers — `main` and `do_execve` —
receive a ready-to-run PC.

### 2.5 The file-length security check

Before allocating and reading `need = a_text + a_data` bytes, the loader
stats the file and rejects any header whose declared segments do not fit:

```c
uint64_t need = (uint64_t)text + data;               /* 64-bit: no 32-bit wrap */
if (flen < 0 || (uint64_t)toff + need > (uint64_t)flen)
        die("... header text/data (0x%x/0x%x) exceed the %ld-byte file", ...);
```

The arithmetic is done in 64 bits precisely so a crafted header with
`a_text + a_data` near `2^32` cannot wrap to a small value and slip past the
bound — image files are untrusted input ([11](11-threat-model.md)).

### 2.6 The era's effect on the load

Under `KernAuto`, `load_aout` re-runs the era detector on the freshly-read text
(§6), updating `Kern` and — unless `DirfmtExplicit` — `Dir42`, so mixed-vintage
`a.out` binaries each run under the ABI they were built for. `load_image` also
resets `Knetbsd = 0` for any `a.out` unless `ForceNetbsd`, so an `a.out` is
BSD-family by default even after an ELF NetBSD binary earlier in an `exec` chain.

---

## 3. ELF loading — `load_elf` (NetBSD/vax)

NetBSD/vax userland is ELF32 for `EM_VAX` (machine 75). It is the *same* VAX
ISA and the *same* `chmk`/carry syscall ABI as the a.out lineage — only the
container, the syscall numbers, and the struct layouts differ. The loader is a
minimal static+dynamic ELF loader; it does not use the host's loader.

### 3.1 Header and program headers

`load_elf_obj` reads the 52-byte ELF header by hand with two little-endian
helpers:

```c
static uint32_t rd32le(const unsigned char *p){ return p[0]|p[1]<<8|p[2]<<16|(uint32_t)p[3]<<24; }
static uint32_t rd16le(const unsigned char *p){ return p[0]|p[1]<<8; }
```

and validates two things, each fatal on mismatch:
`e_ident[EI_CLASS]==1 && e_ident[EI_DATA]==1` (ELF32, little-endian) and
`e_machine == 75` (`EM_VAX`). It then pulls `e_entry`, `e_phoff`,
`e_phentsize`, `e_phnum`. For the main image (`is_main`), it stashes `NB_entry`,
`NB_phent`, `NB_phnum` for the auxv and initialises `NB_phdr_va = 0` (filled in
when the segment containing the program headers is found).

### 3.2 Mapping `PT_LOAD` at `p_vaddr`

Each program header is read (32 bytes) and dispatched by `p_type`:

- **`PT_INTERP` (3)**: the interpreter path is copied into `interp[]` (capped at
  255 bytes) for the caller.
- **`PT_LOAD` (1)**: if `p_filesz > 0`, the file bytes are read into a scratch
  buffer and `guest_write`-n to `pvaddr = p_vaddr + base` (`base` is `0` for the
  main image, `RTLD_BASE` for the interpreter, §3.4).
- Every other `p_type` is skipped.

Two facts are recorded during the loop: if the on-disk segment contains the
program headers (`poff <= phoff < poff + pfilesz`) on the main image, then
`NB_phdr_va = pvaddr + (phoff - poff)` — the *guest VA* of the program-header
table that the auxv `AT_PHDR` must point at; and `top = max(top, pvaddr +
pmemsz)` tracks the highest mapped VA for the break.

### 3.3 The bss tail

Exactly as for a.out (§2.3), when a segment's `p_memsz > p_filesz` the
difference is uninitialised `.bss`: the loader writes only `p_filesz` file bytes
and lets the calloc'd guest pages supply zeros for the tail (`top = pvaddr +
pmemsz; /* bss reads as 0 */`). `load_elf` then sets
`Brk = (top + PGMASK) & ~PGMASK` — the page-rounded top of the last segment.

### 3.4 The dynamic interpreter

If a `PT_INTERP` was present, the image is dynamic: on the real kernel the
interpreter (`ld.elf_so`) is mapped too and *entered first*; it relocates
itself, opens and `mmap`s the `DT_NEEDED` libraries, then jumps to the main
program's entry (which it reads from `AT_ENTRY`). apsim reproduces this:

```c
#define RTLD_BASE 0x70000000u    /* where ld.elf_so itself is placed */
NB_interp_base = RTLD_BASE;
start = load_elf_obj(hostpath_s(interp), RTLD_BASE, 0, 0, 0);
```

- The interpreter is an `ET_DYN` object, loaded at a nonzero `base`
  (`RTLD_BASE`, `0x70000000`) so every `p_vaddr` is biased by it.
- Its `PT_INTERP` path is a *guest* path, resolved through `hostpath_s` to the
  real file under `APSIM_ROOT`.
- `NB_interp_base` becomes the auxv `AT_BASE` (`0` for a static binary); the
  process starts at the interpreter's entry, not the program's.

### 3.5 Universe and the entry `+2`

`load_elf` fixes the universe for an ELF image — `if (!Kopenbsd) Knetbsd = 1;
KernAuto = 0;`. ELF/`EM_VAX` defaults to the NetBSD universe, but OpenBSD/VAX is
*also* `EM_VAX` (same ISA; only the syscall ABI and start protocol differ), so a
requested `Kopenbsd` universe keeps its identity rather than being overwritten
to NetBSD. It applies the same VAX entry convention as a.out (`return start +
2`), but
for a reason that bites harder here. Static `crt0` pads the mask slot with
`nop;nop`, so entering at `+0` happened to work; `ld.elf_so`'s `_rtld_start`
puts a genuine `.word 0` (a zero save mask) there, which as instructions is
`halt`. Entering at `+2` is therefore not cosmetic — it is required for dynamic
images to run at all (per the comment at `load_elf`'s return).

### 3.6 Size validation

The same untrusted-input discipline as a.out applies per segment, in 64-bit
arithmetic:

```c
if (flen < 0 || (uint64_t)poff + pfilesz > (uint64_t)flen)
        die("... PT_LOAD off/filesz (0x%x/0x%x) exceed the %ld-byte file", ...);
```

Short reads of the ELF header, a program header, or a `PT_INTERP`/`PT_LOAD`
body are each caught with their own `die`.

---

## 4. Stack construction

Both builders lay the classic Unix process-start stack: the strings live high
(just below `USRSTACK`), the pointer array lives below them, and the returned
stack pointer is the guest VA of `argc`. `USRSTACK` is the same in both:

```c
#define USRSTACK (0x80000000u - 8u * 512u)   /* 0x7ffff000 */
```

i.e. the top of the guest user address space, less eight 512-byte pages of red
zone. The stack grows *down* from there.

### 4.1 Classic BSD — `setup_stack`

`setup_stack(argc, argv, envp)` computes `nc` (total bytes of all NUL-terminated
arg+env strings), `na` (pointer count = argc + envc), and `ne` (= envc). It puts
the **string area** at `ucp = USRSTACK - nc - 4` (4 bytes of slack below
`USRSTACK`), strings packed upward, and the **pointer array** at
`ap = ucp - na*4 - 3*4` (`na` pointers plus three words: the `argc` cell and two
NULL terminators); `sp = ap` is the return value. It then writes, from `sp`
upward: `argc` (computed as `na - ne`), the argv pointers, a NULL, the envp
pointers, a NULL — filling each string at `strp` as it goes.

```
   high ┌──────────────────────────────┐  0x7ffff000  = USRSTACK
        │  (4 bytes slack)             │
        │  arg/env strings             │  ← ucp = USRSTACK - nc - 4
        │    "prog\0" "arg1\0" ...      │     (strings packed upward)
        │    "HOME=/\0" "PATH=...\0"    │
        ├──────────────────────────────┤
        │  NULL              envp end   │
        │  envp[envc-1]                 │
        │  ...                          │
        │  envp[0]                      │
        │  NULL              argv end   │
        │  argv[argc-1]                 │
        │  ...                          │
        │  argv[0]  → "prog\0"          │
   SP → │  argc                         │  ← ap = sp  (R[SP]=R[FP]=R[AP])
    low └──────────────────────────────┘
```

This is what a 4.1/4.2/4.3BSD (and System III/V) `crt0` expects: it reads `argc`
at the SP, `argv` immediately above, and derives `environ` from the word past
the argv NULL.

### 4.2 NetBSD — `setup_stack_nb`

NetBSD's `crt0 __start` does *not* read `argc` off the raw stack. It is entered
with `r9 = &ps_strings` and `r7 = cleanup`, reads `argc`/`argv`/`environ` out of
the `ps_strings` struct, then locates the ELF `auxv` at
`ps_argvstr[argc + envc + 2]` — i.e. it expects a contiguous SVR4-style vector:

```
argc, argv[], NULL, envp[], NULL, {AT_type, AT_val}..., AT_NULL
```

`setup_stack_nb` therefore lays down both the SVR4 vector *and* a `ps_strings`
struct that points into it:

- `ps = USRSTACK - 16` — the 16-byte `struct ps_strings`
  (`{ char **ps_argvstr; int ps_nargvstr; char **ps_envstr; int ps_nenvstr; }`).
- `strbase = (ps - nc) & ~3u` — word-aligned string area just below it.
- `arr = (strbase - words*4) & ~7u` — the 8-byte-aligned vector base, where
  `words = 1 + argc + 1 + envc + 1 + na` (argc cell, argv ptrs, NULL, envp ptrs,
  NULL, and `na` auxv words).

It writes `argc`, the argv pointers, a NULL, the envp pointers, a NULL, then the
auxv words, filling strings at `strp`. Finally it populates `ps_strings`
(`ps_argvstr = &argv[0]`, `ps_nargvstr = argc`, `ps_envstr = &envp[0]`,
`ps_nenvstr = envc`), records `NB_ps_strings = ps` for `main`/`do_execve` to put
in `r9`, and returns `arr` (the SP, pointing at `argc`).

```
   high ┌──────────────────────────────┐  0x7ffff000  = USRSTACK
        │  struct ps_strings (16 B):   │  ← ps = USRSTACK - 16  (→ R[9])
        │    ps_argvstr  = &argv[0]     │
        │    ps_nargvstr = argc         │
        │    ps_envstr   = &envp[0]     │
        │    ps_nenvstr  = envc         │
        ├──────────────────────────────┤
        │  arg/env strings             │  ← strbase = (ps - nc) & ~3
        │    "prog\0" ... "TERM=...\0"  │
        ├──────────────────────────────┤
        │  AT_NULL, 0                   │  auxv terminator
        │  {AT_RGID, Ggid}             │
        │  {AT_EGID, Ggid}             │
        │  {AT_RUID, Guid}             │
        │  {AT_EUID, Guid}             │
        │  {AT_STACKBASE, USRSTACK}    │
        │  {AT_ENTRY, NB_entry}        │
        │  {AT_FLAGS, 0}               │
        │  {AT_BASE, NB_interp_base}   │
        │  {AT_PAGESZ, 4096}           │
        │  {AT_PHNUM, NB_phnum}        │
        │  {AT_PHENT, NB_phent}        │
        │  {AT_PHDR, NB_phdr_va}       │
        │  NULL              envp end   │
        │  envp[envc-1] ... envp[0]     │
        │  NULL              argv end   │
        │  argv[argc-1] ... argv[0]     │
   SP → │  argc                         │  ← arr = sp  (R[SP]=R[FP]=R[AP])
    low └──────────────────────────────┘
```

The auxv entries (each a `{type, value}` pair of 32-bit words) are:

| `NB_AT_*` | value | source | meaning |
|---|---:|---|---|
| `AT_PHDR` | 3 | `NB_phdr_va` | guest VA of the program-header table |
| `AT_PHENT` | 4 | `NB_phent` | size of one program header (`e_phentsize`) |
| `AT_PHNUM` | 5 | `NB_phnum` | number of program headers (`e_phnum`) |
| `AT_PAGESZ` | 6 | `PGSZ` (4096) | page size the guest should assume |
| `AT_BASE` | 7 | `NB_interp_base` | load base of `ld.elf_so`; `0` if static |
| `AT_FLAGS` | 8 | `0` | (none) |
| `AT_ENTRY` | 9 | `NB_entry` | the **main program's** entry (where rtld jumps) |
| `AT_STACKBASE` | 13 | `USRSTACK` | top of the initial stack |
| `AT_EUID` | 2000 | `Guid` | effective UID |
| `AT_RUID` | 2001 | `Guid` | real UID |
| `AT_EGID` | 2002 | `Ggid` | effective GID |
| `AT_RGID` | 2003 | `Ggid` | real GID |
| `AT_NULL` | 0 | `0` | terminator |

`AT_ENTRY` is why a dynamic image can start at the interpreter yet still find
its own `main`: `ld.elf_so` reads the program's entry from the auxv rather than
from a register. `AT_BASE` tells it where it was itself loaded so it can
relocate. The `AT_*UID`/`AT_*GID` pairs seed the C library's cached credentials
from `APSIM_UID`/`APSIM_GID` without a syscall.

---

## 5. `execve` — `do_execve` (`apsim_io.c`)

Guest `execve` (syscall 59) and the historic `exec` (11) both call `do_execve`.
Unlike host `execve`, there is no new address space and no new host process:
apsim replaces the emulated state *in place* and lets the running `exec()` loop
resume at the new entry.

### 5.1 Gather from the old image, then tear it down

The ordering is critical: the new argv/envp strings live in the *old* guest
memory, which is about to be destroyed, so they must be copied to host memory
first.

1. **Validate before destroying.** `hostpath(pathva)` is `strdup`'d, the file
   is opened, and its first four bytes are checked to be either ELF or one of
   the three a.out magics (`0407`/`0410`/`0413`). A missing file returns `errno`
   and a non-executable returns `ENOEXEC` — both *before* any teardown, so a
   failed `execve` leaves the old image running exactly as on a real kernel.
2. **Copy argv and envp.** Walk the guest argv/envp pointer arrays (each capped
   at 255 entries, each string at 1023 bytes) reading through `r32`/`rb`, and
   `strdup` every string into host `char *argv[256]/envp[256]`.
3. **Reset exec signal semantics.** For signals 1..31: a **caught** handler
   (`Gsig[i] > 1` — a guest handler address belonging to the old image) resets
   to `SIG_DFL`; **ignored** dispositions stay ignored; the mask is preserved;
   the reliable-signal side tables (`Gsig_reliable/_mask/_onstack/_flags`,
   `NbTramp`) and alt-stack/depth state (`Gonstack`, `AltSp`, `SigDepth`,
   `Susp_pending`) are cleared, and `sync_sigign` re-syncs the host disposition.
   This is precisely the POSIX `execve` signal contract ([05](05-signals.md)).
4. **Tear down and load.** `mem_reset()` frees every guest page (and detaches
   any SysV shared-memory attachments — see [08](08-io-filesystem.md); foreign
   pages are skipped, not freed), then `load_image(path)` decodes and maps the
   new binary, setting `Knetbsd`/`Kern`/`Brk` for the new image.

### 5.2 Rebuild the stack and registers

With the new image mapped, the stack is rebuilt from the *host* copies of
argv/envp, choosing the builder by the new image's universe:

```c
sp = Knetbsd ? setup_stack_nb(argc, argv, envc ? envp : 0)
             : setup_stack(argc, argv, envc ? envp : 0);
for (i = 0; i < 16; i++) R[i] = 0;      /* a fresh register file */
R[SP] = R[FP] = R[AP] = sp;
R[PC] = entry;                          /* already entry-mask/ +2 adjusted */
if (Knetbsd) { R[9] = NB_ps_strings; R[7] = 0; }
CC_N = CC_Z = CC_V = CC_C = 0;
```

The host copies of `path`/`argv`/`envp` are then freed. Zeroing the whole
register file first means no old-image register content leaks into the new
program — only `SP`/`FP`/`AP`/`PC` (and `r9`/`r7` for NetBSD) carry defined start
values, matching a real kernel `exec`.

### 5.3 Returning into the new image

On success `do_execve` returns `0`, and the syscall case does a **bare
`return`**:

```c
case 59:                                  /* execve(path, argv, envp) */
        e = do_execve(...);
        if (e == 0)
                return;                   /* new image running */
        break;                            /* nonzero: fall through to errno commit */
```

That bare `return` is the whole trick. It bypasses the syscall coordinator's
result-commit path entirely — the flow [04](04-syscalls.md) describes as the
*context-replaced* case (no `R0`/`R1`/carry write-back, no PC restore). Because
the coordinator never runs, the freshly-seeded `R[PC]`, `R[SP]`, and condition
codes survive untouched, and the `exec()` loop simply fetches the next
instruction — which is now the first instruction of the new image. On failure
`do_execve` returns an errno, the `case` `break`s, and the coordinator commits
that errno with the carry (error) flag, exactly like any other failed syscall.

### 5.4 Trace stop for a traced execve

If the guest process is being traced (`Traced`), `do_execve` posts a synthetic
`SIGTRAP` before the first instruction of the new image:

```c
Pending[5] = 1; SigRaised = 1; GSI[5].code = 3;   /* si_code = TRAP_EXEC */
```

The `si_code` of `3` (`TRAP_EXEC`) is load-bearing: NetBSD `gdb` re-tags the
stopped thread's ptid only for `si_code > SI_USER`, so a plain trap would not
register as an exec-stop ([09](09-ptrace.md)).

### 5.5 Interaction with multithreaded `fork`

`execve` in a multithreaded guest is almost always preceded by a `fork`. The
`fork` case ([06](06-lwp-gil-threads.md)) is a real host `fork`; in the child,
if the parent had more than one LWP, `lwp_fork_child_reset()` collapses the LWP
table to the surviving thread as LWP 1 (re-initialising the GIL mutex/cond,
freeing the other slots) — the POSIX rule that only the forking thread survives.
`do_execve` makes no LWP calls of its own; it relies on that already-single-LWP
child, rebuilds one clean context, and (via the child's `trace_reopen`) lands
its trace in its own `trace.<pid>` file under `APSIM_TRACEDIR`.

---

## 6. Era / universe auto-detection

When `VAX11_UNIVERSE` is unset or `auto`, `KernAuto` is set and the loader must
decide, per `a.out` image, whether it is a 4.1-or-earlier or a 4.2+ binary —
because the same syscall numbers mean different things across that boundary, and
the directory on-disk format changed with it.

### 6.1 The scan — `text_uses_42_syscall`

The heuristic exploits a fact of the VAX BSD syscall numbering: every V7 / 3BSD
/ 4.1 syscall number is `<= 63`; 4.2 added the higher numbers and *reused* 38
and 40 (unused in 3BSD) for `stat`/`lstat`. So a text segment that invokes any
syscall `>= 64`, or specifically 38 or 40, must be 4.2-or-later.

`text_uses_42_syscall` linearly scans the text bytes for the `chmk` opcode
(`0xbc`) and decodes its immediate operand:

```c
if (b[i] != 0xbc) continue;                 /* chmk */
int c = b[i+1], num;
if (c < 0x40)               num = c;                        /* short literal */
else if (c == 0x8f && ...)  num = b[i+2] | (b[i+3] << 8);   /* word immediate */
else                        continue;
if (num >= 64 || num == 38 || num == 40) return 1;          /* 4.2-only */
```

It recognises the two operand encodings a compiler actually emits for the call
number: a **short literal** (operand byte `< 0x40`, the number *is* the byte) and
a **word immediate** (`0x8f` PC-autoincrement prefix then a 16-bit LE value). Any
`chmk` with a 4.2-only number returns `1`; otherwise the scan yields `0`. It is a
heuristic, not a proof — but robust in practice, since these binaries were
compiled, not hand-crafted to straddle the boundary.

### 6.2 Applying the verdict

Inside `load_aout`, under `KernAuto`, `Kern` becomes
`text_uses_42_syscall(buf,text) ? 42 : 41` and — unless the operator pinned the
format with `APSIM_DIRFMT` (`DirfmtExplicit`) — `Dir42 = (Kern >= 42)` follows
(FFS `struct direct` for 4.2+, the 16-byte V7/4.1 entry otherwise). Because this
runs inside `load_aout`, it re-fires on every `execve`, so each image in an
`exec` chain is judged on its own text.

### 6.3 ELF and `ForceNetbsd`

Two paths short-circuit the a.out scan:

- **ELF**: `load_elf` sets `Knetbsd = 1` (unless `Kopenbsd` was requested — both
  are `EM_VAX`, §3.5) and clears `KernAuto` — an ELF/`EM_VAX` file is a modern
  universe (NetBSD or OpenBSD), so no a.out era scan is needed.
- **`ForceNetbsd`** (`VAX11_UNIVERSE=netbsd`): the a.out probes in the test suite
  are built as `a.out` but must be run under the NetBSD ABI. `ForceNetbsd`
  keeps `Knetbsd` set across an `a.out` load — recall `load_image` otherwise
  resets `Knetbsd = 0` for any a.out — so those probes exercise the NetBSD
  syscall/struct layer without an ELF container.

The a.out default, absent forcing, is a BSD-family universe (`Kern`,
`Ksys3`/`Ksvr2`), never NetBSD.

---

## 7. `load_image` — the dispatcher

Both `main` and `do_execve` enter through `load_image`, which peeks the first
four bytes, publishes the program name, and routes to the right loader:

1. Open the file, read 4 bytes of magic (fatal on short header).
2. `prctl(PR_SET_NAME, basename(path))` — publish the guest program name as this
   host process's `comm`. This is where `KERN_PROC2` (guest `ps`) reads `p_comm`
   from, and it survives an in-process guest `exec` in a way host `argv[0]` does
   not.
3. `0x7f 'E' 'L' 'F'` ⇒ `return load_elf(path)` (entry is real code plus the
   `+2`, §3.5). Otherwise it is an a.out: `if (!ForceNetbsd) Knetbsd = 0` (BSD
   unless forced), then `return load_aout(path) + 2` (the entry-mask skip, §2.4).

So `load_image`'s return value is always the exact PC to run: callers never
apply the `+2` themselves, and need not know which container the file was.

---

## 8. Invariants a maintainer should preserve

- `load_image` returns a **ready-to-run PC** — the a.out entry-mask skip and the
  ELF `+2` are already applied inside it; no caller adds `+2`.
- Every image-file field that drives allocation (`a_text`/`a_data`,
  `p_off`/`p_filesz`) is bounds-checked against the actual file length in 64-bit
  arithmetic before use ([11](11-threat-model.md) treats input files as
  untrusted).
- The a.out data VA rounds to the historical `NBPG = 512`, not the emulator's
  4 KB `PGSZ`; bss and the ELF bss-tail rely on zero-filled (calloc'd) guest
  pages ([01](01-guest-machine.md)).
- The guest stack's returned SP always points at `argc`, with
  `R[SP]=R[FP]=R[AP]` seeded to it; NetBSD additionally needs
  `R[9]=NB_ps_strings` and `R[7]=0` for `crt0`.
- `execve` copies argv/envp to host memory **before** `mem_reset`, validates the
  new file **before** teardown, zeroes the register file so no old-image state
  leaks, and returns into the new image via the bare-`return`
  "context-replaced" flow ([04](04-syscalls.md)) that bypasses the syscall
  result coordinator. A multithreaded `fork` before it is collapsed to one LWP
  by `lwp_fork_child_reset` ([06](06-lwp-gil-threads.md)).

Continue with [08 — I/O and the filesystem view](08-io-filesystem.md).
