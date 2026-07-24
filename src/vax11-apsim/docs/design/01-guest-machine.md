# 01 — The guest machine: memory, registers, decode, execute

This document describes the core of the emulated VAX in `apsim_core.c`: the guest
address space and its page table, the memory accessors, the register file and
condition codes, the fetch/decode/execute loop `exec()`, and — the centrepiece —
the generic operand decoder `decode_opnd`. Everything else in apsim
(instructions [02](02-instruction-set.md), floating point and vector
[03](03-floating-point-vector.md), syscalls [04](04-syscalls.md), signals
[05](05-signals.md), threads [06](06-lwp-gil-threads.md)) is built on the
machinery here.

This document assumes the terms established in [00 — Overview](00-overview.md):
*guest* (the 32-bit VAX program) vs *host* (this Linux process), `Optab` (the
operand-signature table), the operand *access class* and *data type*, and *LWP*
(a guest thread of control, one per host pthread). Source is cited as
`file:function`; line numbers drift, names are stable.

All of this lives in one translation unit on purpose. Per `apsim_core.c`'s header
comment, it is "the hot path, kept in one translation unit so the interpreter
inlines its accessors; it is the only unit that pulls in the shared ISA and
softfloat tables, so `Optab` et al. stay a single instance." The accessors, the
decoder, and the `exec()` `switch` share the file so the compiler inlines across
them.

---

## 1. The guest address space and its page table

The guest sees a flat 32-bit virtual address space, `0x00000000`–`0xffffffff`
(4 GiB). apsim does **not** emulate a VAX MMU — there are no PTEs, no access
modes, no page protection in the VAX sense. What it maintains is simply a *sparse
map* from guest VA to host bytes, so that a program which only ever touches a few
megabytes does not cost 4 GiB of host RAM. That map is a conventional two-level
page table (`apsim_core.c`, top of file).

### 1.1 Page geometry

```c
#define PGBITS 12                     /* 4 KiB page */
#define PGSZ   (1u << PGBITS)         /* 4096 */
#define PGMASK (PGSZ - 1)             /* 0x00000fff */
#define L1BITS 10                     /* 1024 L1 slots */
#define L2BITS (32 - PGBITS - L1BITS) /* 10 -> 1024 L2 slots */

unsigned char **L1[1u << L1BITS];     /* [1024] -> [1024] -> page(4096) */
```

`L1` is a file-scope array of 1024 pointers. Each non-null `L1[i1]` points to a
heap-allocated array of 1024 `unsigned char *` (the L2 table). Each non-null
`L2[i2]` points to a 4096-byte host page holding the guest bytes. The three levels
multiply out to exactly the address space: `1024 × 1024 × 4096 = 2^32`.

### 1.2 How a VA splits

`pageptr` (`apsim_core.c:pageptr`) and `set_page` decompose a VA identically:

```c
uint32_t i1 = va >> (PGBITS + L2BITS);              /* va >> 22 */
uint32_t i2 = (va >> PGBITS) & ((1u << L2BITS) - 1);/* (va >> 12) & 0x3ff */
uint32_t off = va & PGMASK;                          /* va & 0xfff */
```

| field | bits of the VA | width | count | selects |
|---|---|---:|---:|---|
| L1 index `i1` | `<31:22>` | 10 | 1024 | which L2 table (`L1[i1]`) |
| L2 index `i2` | `<21:12>` | 10 | 1024 | which page (`L1[i1][i2]`) |
| page offset `off` | `<11:0>` | 12 | 4096 | byte within the page |

So a VA is `i1:i2:off` = `10:10:12` bits. The offset is applied by the accessors
as `p[va & PGMASK]`; `pageptr` returns only the page base.

### 1.3 Allocate-on-demand: `pageptr` and the `alloc` flag

```c
static unsigned char *
pageptr(uint32_t va, int alloc)
{
    ... compute i1, i2 ...
    unsigned char **l2 = L1[i1];
    if (!l2) {
        if (!alloc) return 0;             /* read of an unmapped region */
        l2 = xcalloc(1u << L2BITS, sizeof *l2);
        L1[i1] = l2;
    }
    if (!l2[i2]) {
        if (!alloc) return 0;
        l2[i2] = xcalloc(PGSZ, 1);        /* zero-filled page */
    }
    return l2[i2];
}
```

The `alloc` flag is what distinguishes a **read** from a **write** at the
page-table level:

- `pageptr(va, 0)` — used by reads. If either level is missing it returns `NULL`
  without allocating. The caller (`rb`) treats `NULL` as "reads as zero".
- `pageptr(va, 1)` — used by writes. It materialises whatever levels are missing,
  zero-filling the new L2 table and the new page with `xcalloc`, and returns a
  real pointer the caller can store into.

`xcalloc` (`apsim_core.c:xcalloc`) is the emulator's own checked allocator: it
`die()`s on failure rather than returning `NULL`, because a page-table allocation
is not something the guest can be told about — there is no VAX-visible "out of
swap" here. (Guest-driven allocations, e.g. syscall scratch buffers, are bounded
by `GIOMAX` and return `ENOMEM` to the guest instead; see [04](04-syscalls.md).)

### 1.4 Unmapped reads are zero; writes allocate

This is the model, from `apsim_core.c:rb`'s comment:

> an unmapped page reads as zero: bss and fresh stack are zero-filled memory in a
> real address space, and the guest never sees a fault for touching them. (Writes
> allocate on demand.)

Two consequences worth internalising: (1) there is **no** SIGSEGV for a wild guest
pointer — a read of an unmapped VA yields 0, a write silently allocates a fresh
zero page and succeeds. This matches a real Unix process's bss and downward stack,
but means apsim will *not* catch a guest scribbling into a bogus address; it just
grows the page table. That is acceptable for a user-mode interpreter (not a memory
checker; see [00](00-overview.md) and [11](11-threat-model.md)). (2) Because writes
always allocate, the working set grows monotonically within an image; `exec` of a
new image (below) is what frees it.

### 1.5 `fault()`

`apsim_core.c:fault` is the hard addressing-fault path: it `die()`s with the VA,
a label, and `R[PC]`, which triggers the recent-PC ring dump (§4.2). It is
forward-declared near `pageptr` for symmetry with a faulting memory model, but in
the current code **nothing calls it** — the accessors never fault (unmapped reads
return zero, writes allocate). Contrast `raise_fault` (§4.4), which is the
*deliverable* fault path (SIGILL/SIGTRAP/SIGFPE to a guest handler), used
throughout `exec()`.

### 1.6 `mem_reset` and shared segments

`apsim_core.c:mem_reset` walks the whole table, `free()`s every allocated page and
L2 table, and clears `L1[]`, then `shmdt`s every SysV attachment. It is called by
`execve` to start a fresh image in the same host process (see
[07](07-process-loading.md)). The one subtlety: it **skips** pages belonging to an
attached shared-memory segment (`shm_att_of(va) >= 0`), because those slots point
into a host `shmat` mapping, not `malloc`ed memory, so `free()`ing them would
corrupt the heap. Its companion `set_page` (`apsim_core.c:set_page`) installs such
a foreign page pointer into a slot, or forgets a slot without freeing (`p == 0`,
detach); it likewise guards its `free()` with `shm_att_of`. The shared-memory story
is the province of [08](08-io-filesystem.md); it is noted here only to explain
those `shm_att_of` guards.

---

## 2. Memory accessors

All guest memory traffic goes through six functions, plus two bulk helpers. They
are **byte-based**: multi-byte quantities are assembled from / disassembled to
individual `rb`/`wb` calls, little-endian, with no `*(uint32_t *)` type punning.

```c
unsigned char rb(uint32_t va);              /* read byte  (0 if unmapped) */
void          wb(uint32_t va, unsigned char v); /* write byte (allocates) */

uint16_t r16(uint32_t va) { return rb(va) | (rb(va+1) << 8); }
uint32_t r32(uint32_t va) { return rb(va) | (rb(va+1)<<8) | (rb(va+2)<<16)
                                          | ((uint32_t)rb(va+3) << 24); }
void     w16(uint32_t va, uint16_t v){ wb(va,v); wb(va+1,v>>8); }
void     w32(uint32_t va, uint32_t v){ wb(va,v); wb(va+1,v>>8);
                                        wb(va+2,v>>16); wb(va+3,v>>24); }
```

### 2.1 Why byte-based

Three reasons, all of which the build-flags documentation ([10](10-build-and-testing.md))
treats as correctness requirements rather than style:

- **No unaligned host access.** The VAX permits a longword read or write at *any*
  byte address; operands are routinely unaligned. Assembling from single-byte
  accesses means the host never performs an unaligned wide load, so the code is
  correct even on hosts where an unaligned `*(uint32_t *)` would fault or be slow.
- **No strict-aliasing UB.** Guest pages are `unsigned char *`; reinterpreting them
  through a `uint32_t *` would be undefined under strict aliasing. Byte access
  sidesteps that entirely. (apsim is nonetheless built with
  `-fno-strict-aliasing` as a guarantee — the Makefile explains guest memory is
  "read and written through pointers of different types; strict aliasing would
  make that UB" — but the accessors themselves do not rely on it.)
- **Endianness-explicit.** The little-endian byte order is *constructed* by the
  shifts, so a longword has the VAX's byte order regardless of the host's. On the
  actual LP64 little-endian host the order happens to match, but nothing depends
  on that coincidence.

One easy-to-miss detail: in `r32`, only the top byte is cast —
`(uint32_t)rb(va+3) << 24`. `rb` returns `unsigned char`, which promotes to `int`;
`255 << 24` overflows a 32-bit signed `int` (UB), whereas the lower shifts
(`<< 8`, `<< 16`) stay within `int` range. The cast forces the top shift into
`unsigned`. Keep it if you ever refactor these.

### 2.2 Bulk copy

`guest_read(va, dst, n)` and `guest_write(va, src, n)` are byte loops over
`rb`/`wb`, used by the syscall layer to marshal buffers across the two address
spaces; they inherit the read-as-zero / write-allocates semantics for free.

### 2.3 The write watchpoint (`APSIM_WATCH`)

`wb` carries an optional watchpoint (`apsim_core.c`, globals `g_watch`/`g_pc`):

```c
if (g_watch && va >= g_watch && va < g_watch + 4)
    fprintf(stderr, "[watch %08x <- %02x @pc=%08x  (was %02x)]\n",
            va, v, g_pc, p[va & PGMASK]);
```

When the environment variable `APSIM_WATCH` names an address, every byte write
into `[g_watch, g_watch+4)` is logged with the value written, the *old* value, and
the current instruction PC. `g_pc` is set to the instruction's PC once per turn of
`exec()` (§4), so the watchpoint report names the guilty instruction. This is a
debugging aid for tracking down guest memory corruption; it costs one always-taken
`if (g_watch)` on every byte write, negligible when unset.

---

## 3. The register file and condition codes

### 3.1 `R[16]` and the special registers

```c
_Thread_local uint32_t R[16];  /* r0..r11, ap=12, fp=13, sp=14, pc=15 */
#define AP 12
#define FP 13
#define SP 14
#define PC 15
```

The 16 general registers are one flat array. R0–R11 are general; R12–R15 have the
VAX's architectural roles — argument pointer, frame pointer, stack pointer, and
program counter. There is no separate PC "register" outside `R[]`: the instruction
stream pointer *is* `R[PC]`, and the decoder advances it in place (§5). This is why
the PC participates in addressing modes (PC-relative displacement, immediate,
absolute) exactly like any other register.

### 3.2 Condition codes

```c
_Thread_local int CC_N, CC_Z, CC_V, CC_C;  /* negative, zero, overflow, carry */
```

The four VAX condition codes are kept as four separate `int`s, not packed into a
PSW word. Instructions set them directly (`CC_Z = (a == b)`, etc.). When a packed
form is needed — for `sigcontext`, `movpsl`, or `rei` — `pack_ps`/`unpack_ps`
(`apsim_signal.c`) convert to/from the low nibble of the PSW:

```c
uint32_t pack_ps(void)  { return (CC_C?1:0)|(CC_V?2:0)|(CC_Z?4:0)|(CC_N?8:0); }
void     unpack_ps(uint32_t ps){ CC_C=ps&1; CC_V=(ps>>1)&1;
                                 CC_Z=(ps>>2)&1; CC_N=(ps>>3)&1; }
```

The trap-enable and privilege bits of a real PSL are not modelled; only C/V/Z/N
(bits 0–3) are meaningful. See [05](05-signals.md) for how these flow through
signal-context save/restore.

### 3.3 Why `__thread`

`R[]` and `CC_*` are `_Thread_local` (`__thread` storage). apsim runs **one host
pthread per guest LWP**, all sharing the guest address space under a global
interpreter lock (the GIL). With the CPU context in thread-local storage, a
"context switch" between guest threads is just a change of which host thread holds
the GIL — there is no register save area to swap, since each host thread already
has its own `R[]`/`CC_*` (and per-LWP signal state: `Gsigmask`, `SigDepth`,
`PreemptCtr`, …). This is [06](06-lwp-gil-threads.md); here it suffices that every
function below operates on *the calling thread's* registers.

### 3.4 Condition-code and sign helpers

A small set of helpers, used pervasively by the instruction implementations:

| helper | where | does |
|---|---|---|
| `setNZ(int32_t v)` | `apsim_call.c` | `CC_N = v<0; CC_Z = v==0`. Caller passes an already sign-extended value. |
| `sext(uint32_t v, int type)` | `apsim_core.c` (static) | sign-extend a loaded operand to `int32_t` by its width: `(int8_t)` for TYPB, `(int16_t)` for TYPW, else as-is. |
| `sext64(uint32_t v, int type)` | `apsim_call.c` | same, to `int64_t` — used for overflow checks (a wider result than the type can hold sets V). |
| `maskby(uint32_t v, int type)` | `apsim_call.c` | mask to the type's width (`& 0xff`, `& 0xffff`, or none) — used for unsigned comparisons and carry. |
| `cc_logical(uint32_t r, int type)` | `apsim_core.c` (static) | the logical-op CC setter: `CC_N = sext(r)<0; CC_Z = maskby(r)==0; CC_V = 0`. Leaves C untouched. |

The recurring idiom in the ALU cases is: compute in 64-bit, store the truncated
result, `setNZ(sext(result, type))` for N/Z at the operand width, then
`CC_V = (sext64(result,type) != result)` to detect overflow, and a type-specific
carry. See [02](02-instruction-set.md) for the per-instruction detail; the point
here is that `type` (the operand width) parameterises all of them.

---

## 4. The fetch/decode/execute loop: `exec()`

`apsim_core.c:exec` is the interpreter's main loop: an unbounded `for(;;)` that
never returns (the guest exits, or apsim `die()`s, from inside it). It holds a
fixed operand array `struct opnd ops[6]` — the VAX has at most six operands per
instruction (`addp6`, `emod`, the `movtc`/`movtuc` string-translate ops). Each
turn does the following.

### 4.1 Between-instruction housekeeping (top of the loop)

Before fetching, the loop handles asynchronous business so that it happens at a
clean instruction boundary:

1. **Preemption tick.** `if (--PreemptCtr <= 0)` resets `PreemptCtr` to
   `PREEMPT_SLICE` (20000 instructions) and, *only if more than one LWP is live*
   (`Nlwp > 1`), calls `gil_yield()` to hand the GIL to a waiting sibling. The
   comment notes the slice is deliberately small so a freshly created second LWP
   starts getting turns within one slice, and that `gil_yield` is a no-op when
   nobody is waiting, so a single-LWP program pays only the decrement. See
   [06](06-lwp-gil-threads.md).
2. **Signal return.** `if (R[PC] == SIG_RET_MAGIC)` — the sentinel PC
   `0xfffffffe` that apsim plants as the return address of a signal handler —
   invokes `do_sigreturn`. See [05](05-signals.md).
3. **Signal delivery.** `if (SigRaised) deliver_signals()` — pending signals are
   delivered here, between instructions, never mid-instruction.

### 4.2 Recent-PC ring

Every turn records the instruction PC into a 16-entry ring for post-mortem
diagnostics:

```c
uint32_t opc_pc = R[PC];
g_pcring[g_pcri] = opc_pc;
g_pcri = (g_pcri + 1) % PCRING_N;      /* PCRING_N == 16 */
if (g_pcn < PCRING_N) g_pcn++;
```

`pcring_dump` (`apsim_core.c:pcring_dump`, called from `die`) prints these
oldest-to-newest, so a fatal error shows the last 16 instruction addresses
executed on the failing thread. `opc_pc` — the PC of the instruction *before*
`R[PC]` is advanced — is used throughout the loop for diagnostics and for rewinding
PC on a fault (§4.4).

### 4.3 Opcode fetch and the escape prefixes

```c
int op = rb(R[PC]++);
```

The opcode is one byte, and fetching it post-increments `R[PC]` to the first
operand specifier. Three byte values are escapes:

| first byte | name | action | `op` becomes |
|---|---|---|---|
| `0xfd` | ESCD | fetch a second byte | `0x100 \| byte` |
| `0xff` | ESCF | fetch a second byte | `0x200 \| byte` |
| `0xfe` | (reserved) | reserved-instruction fault | — |

- **ESCD (`0xfd`)** is the G_floating / H_floating / octaword / vector extension.
  Its two-byte opcodes are folded into `0x100 | secondbyte`, giving the
  `0x140`–`0x1ff` range used by the shared tables and by `das`. Vector
  instructions (VAX 6000/9000) ride the same ESCD space; see
  [03](03-floating-point-vector.md).
- **ESCF (`0xff`)** is only `bugw` (`FF FE` → `0x2fe`) and `bugl` (`FF FD` →
  `0x2fd`), the bugcheck instructions, encoded `0x200 | secondbyte`. Both always
  take a reserved-instruction fault.
- **`0xfe`** is an unassigned escape: `raise_fault(4)` (SIGILL) if the guest has a
  handler, else `die()`.

This `0x100`/`0x200` folding is exactly how `Optab` is dimensioned (768 = three
256-entry planes; §6) and how `das`/`as` encode the same two-byte opcodes, so the
three tools agree.

### 4.4 Table lookup and the unimplemented-opcode fault

```c
od = &Optab[op];
if (!od->seen) {
    if (raise_fault(4)) { R[PC] = opc_pc; continue; }  /* -> SIGILL */
    die("unknown opcode 0x%03x (pc=0x%08x)", op, opc_pc);
}
na = od->nargs;
```

`Optab[op]` is the operand-signature descriptor (§6). Its `seen` flag is set iff
the opcode was populated from the instruction tables at startup. A cleared `seen`
means the byte is not a known opcode:

- `raise_fault(4)` (`apsim_lwp.c:raise_fault`) tries to make this a guest-visible
  **reserved-instruction fault** → SIGILL. It returns non-zero if it queued the
  signal (either the guest installed a handler, or the process is being traced and
  the fault becomes a trace event). In that case the loop **rewinds** `R[PC] =
  opc_pc` — so the guest handler, or the debugger, sees PC pointing *at* the
  offending instruction — and `continue`s.
- If `raise_fault` returns 0 (no handler, not traced), the gap is a genuine
  emulation hole and apsim `die()`s, naming the opcode and PC. The design keeps
  emulation gaps *visible* rather than silently skipping them.

`raise_fault` is the general "deliver a synchronous CPU fault to the guest"
primitive, reused by `exec` for the reserved/privileged instructions (`halt`,
`mtpr`, `chme`, `bugcheck`, …), the divide-by-zero cases (`raise_fault(8)` →
SIGFPE), and `bpt` (`raise_fault(5)` → SIGTRAP). Note the difference in PC
handling between a *fault* (rewind PC to `opc_pc`, e.g. reserved instruction) and a
*trap* (`bpt` leaves PC past the instruction, since a breakpoint resumes after it).
See [05](05-signals.md)/[09](09-ptrace.md) for `raise_fault`'s routing.

### 4.5 Opcode coverage, tracing, watchpoint

- **Coverage (`APSIM_OPCOV`).** If `OpcovPath` is set, `OpcovHit[op] = 1` marks the
  opcode executed; `opcov_dump` appends the hit set (`%03x` lines) at exit.
  `OpcovHit` is dimensioned `0x300` for all three planes. `tests/opcov.sh` runs the
  suite this way; see [10](10-build-and-testing.md).
- **Trace (`-t`).** If `Trace`, the loop prints PC, mnemonic, R0–R11, and SP before
  executing; `APSIM_TRACEDIR` (`trace_reopen`) can redirect it to a per-pid file so
  a forked tree does not interleave. `TraceSys` (`-s`) is the syscall trace
  ([04](04-syscalls.md)).
- **Watchpoint.** `if (g_watch) g_pc = opc_pc;` records the instruction PC for the
  `wb` watchpoint (§2.3).

### 4.6 The operand-decode pass

```c
for (i = 0; i < na; i++) {
    int at = od->argt[i], access = at & ACCESSMASK, t = at & TYPMASK;
    decode_opnd(&R[PC], access, t, &ops[i]);
    if (i == 0) type = t;   /* the dominant data type of the op */
}
```

For each of the descriptor's `na` operands, the loop splits the packed
signature byte `argt[i]` into an **access class** (`at & ACCESSMASK`) and a **data
type** (`at & TYPMASK`), then calls `decode_opnd` — which reads specifier and
inline bytes straight out of the instruction stream via `&R[PC]`, advancing it.
`type` is snapshotted from operand 0 as the instruction's *dominant data type*.
Many opcodes are size-generic — `addb2`/`addw2`/`addl2` share one `case` and
branch on `type` — and operand 0's width is the operation's width. (Opcodes whose
operands differ in width, e.g. `movzbl`, hard-code their types in the `case` and
ignore `type`.)

### 4.7 The dispatch switch and its default

`switch (op)` selects the implementation. The cases are grouped by function in the
source (control, MOV/CLR/MOVA, ALU, logic, branches, string/decimal, bit-field,
call/return, `chmk`), all documented in [02](02-instruction-set.md). The one
structural point for this document is the **default**:

```c
default:
    if (fp_dispatch(op, ops, type))   /* F/D/G/H + vector, apsim_core.c */
        break;
    if (raise_fault(4)) { R[PC] = opc_pc; break; }   /* -> SIGILL */
    die("unimplemented opcode 0x%02x %s (pc=0x%08x)", op, od->name, opc_pc);
```

Any opcode not handled by the integer/CISC switch is offered to `fp_dispatch`
(the scalar-FP and vector core, [03](03-floating-point-vector.md)). If *that*
returns 0 the opcode is a real gap, handled by the same fault-or-die logic as an
unknown opcode. `fp_dispatch` is forward-declared right after `struct opnd` (it
takes `struct opnd *`, so it cannot go in `apsim.h`, which deliberately omits the
ISA types).

### 4.8 Single-step tail

After the switch:

```c
if (TraceStep) {
    TraceStep = 0;
    Pending[5] = 1; SigRaised = 1; GSI[5].code = 2;  /* SIGTRAP, TRAP_TRACE */
}
```

`TraceStep` implements `PT_STEP`: after exactly one instruction, queue a SIGTRAP
with `si_code = TRAP_TRACE`, which the top-of-loop delivery turns into a
trace-stop. See [09](09-ptrace.md).

---

## 5. The operand-decode model: `decode_opnd`

`apsim_core.c:decode_opnd` is the heart of the interpreter. It resolves one
operand specifier into a `struct opnd`, applying auto-increment/decrement side
effects and PC advances exactly as the CPU does, and — depending on the access
class — either *loads* the operand value now or *records where to store it later*.

### 5.1 `struct opnd`

```c
struct opnd {
    int      isreg; /* value/target is register `reg`, else memory at `addr` */
    int      reg;   /* register number (0..15) when isreg */
    uint32_t addr;  /* effective address (memory), or branch/address target */
    uint32_t val;   /* loaded value (read/modify); low 32 bits for Q/D/G/H */
    uint32_t val2;  /* bits <63:32>  for TYPQ/TYPD/TYPG            */
    uint32_t val3;  /* bits <95:64>  for TYPH / octaword (16 bytes) */
    uint32_t val4;  /* bits <127:96> for TYPH / octaword            */
    int      lit;   /* operand was a short-literal / immediate       */
};
```

A decoded operand is *either* a register (`isreg`, `reg`) *or* a memory location
(`addr`). For read/modify operands the value is already loaded into `val`
(+`val2..val4` for multi-longword types); for write/address operands only the
target is recorded and the instruction stores through it afterward. `lit` marks
short-literal and immediate operands (informational; a few instructions care).

### 5.2 The signature: `nb`, access class, data type

```c
int nb = tybytes(type);   /* {B,W,L,Q,F,D,G,H} -> {1,2,4,8,4,8,8,16} */
```

`tybytes` (`vaxisa.h`) gives the operand's byte width from its data type. This
width is used everywhere: how many bytes an immediate spans, how far
`(Rn)+`/`-(Rn)` step, how many longwords to load or store, and — critically — the
**index scale** for mode 4 (§5.5). A wrong `type` in the table is a wrong stride;
this is the exact hazard the `mnegw` fix in §6 corrects.

The **access class** drives load-vs-target:

| class | macro | value | decoder does |
|---|---|---|---|
| read | `ACCR` | `1<<3` | resolve address/register, **load** `val` (+high longwords) |
| write | `ACCW` | `2<<3` | resolve target only; **no load** |
| modify | `ACCM` | `ACCR\|ACCW` | resolve, **load** (instruction stores back later) |
| address | `ACCA` | `8<<3` | resolve address only; the *address itself* is the value |
| branch | `ACCB` | `4<<3` | no specifier byte; read inline displacement, compute target |

Concretely, the decoder loads a value exactly when `access == ACCR || access ==
ACCM`. For `ACCW`/`ACCA` it leaves `val == 0` and the instruction uses `o->addr`
(or `o->isreg`/`o->reg`) as the store target or, for `ACCA`, as the operand value
(e.g. `movab` stores `ops[0].addr`). For `ACCM` the operand is both loaded and
stored back — read now, write later through the same descriptor.

### 5.3 Branch operands (`ACCB`) — no specifier byte

A branch displacement is *not* introduced by a specifier byte; it is a raw signed
displacement inline in the stream, of the operand's type width:

```c
if (access == ACCB) {
    int32_t d;
    if (nb == 1) d = (int8_t)rb(*pc),  *pc += 1;   /* ACCB+TYPB: byte disp */
    else         d = (int16_t)r16(*pc), *pc += 2;  /* ACCB+TYPW: word disp */
    o->addr = *pc + d;   /* target relative to the address AFTER the disp */
    return;
}
```

The target goes in `o->addr` and is computed relative to `*pc` *after* the
displacement has been consumed — i.e. relative to the next byte, which is VAX
PC-relative branch semantics. The branch instructions then do `BRANCH(cond,
ops[k].addr)`. `BRANCH` (a macro in both `apsim_core.c` and `apsim.h`) is just
`if (cond) R[PC] = tgt`.

### 5.4 The specifier byte

For every non-branch operand the first byte is the specifier:

```c
spec = rb((*pc)++);
mode = (spec >> 4) & 0xf;   /* top nibble */
reg  = spec & 0xf;          /* bottom nibble */
```

The top nibble is the addressing mode, the bottom nibble the register — except for
modes 0–3, where the whole byte is a 6-bit literal.

### 5.5 Every addressing mode

| mode (hi nibble) | specifier | name | what the decoder builds |
|---|---|---|---|
| 0–3 | `0x00`–`0x3f` | short literal | `lit=1`, `val = spec` (0..63); for F/D/G/H a float bit-pattern (§5.6) |
| 4 | `4x` | indexed `[Rx]` | recurse on the *base* specifier that follows; `base.addr += R[x]*nb` |
| 5 | `5n` | register `Rn` | `isreg=1, reg=n`; for read/modify load from `R[n]` (+`R[n+1..]`) |
| 6 | `6n` | register deferred `(Rn)` | `addr = R[n]` |
| 7 | `7n` | autodecrement `-(Rn)` | `R[n] -= nb; addr = R[n]` |
| 8 | `8n`, n≠PC | autoincrement `(Rn)+` | `addr = R[n]; R[n] += nb` |
| 8 | `8F` | immediate `#lit` | `lit=1`; `nb` inline bytes are the value; `*pc += nb` |
| 9 | `9n`, n≠PC | autoincrement deferred `*(Rn)+` | `addr = r32(R[n]); R[n] += 4` |
| 9 | `9F` | absolute `*#addr` | `addr = r32(*pc); *pc += 4` |
| A | `An` | byte displacement `disp(Rn)` | `addr = (n==PC?*pc:R[n]) + (int8)disp` |
| B | `Bn` | byte disp deferred `*disp(Rn)` | as A, then `addr = r32(addr)` |
| C | `Cn` | word displacement | as A with `(int16)disp` |
| D | `Dn` | word disp deferred | as C, then `r32` |
| E | `En` | long displacement | as A with `(int32)disp` |
| F | `Fn` | long disp deferred | as E, then `r32` |

Notes that matter when modifying the decoder:

- **Short literal (0–3).** Since `spec = (mode<<4) | reg` with mode 0..3, the byte
  is `0x00`–`0x3f`, i.e. the value 0..63; for integer types `o->val = spec`.
- **Immediate vs autoincrement (mode 8).** `(Rn)+` with `reg == PC` (`0x8F`) is the
  immediate form: the operand's `nb` bytes follow inline and are loaded full-width
  (`val`..`val4`, §5.7), then `*pc` steps past them. This is literally `(PC)+`.
- **Absolute vs autoincrement-deferred (mode 9).** `*(Rn)+` dereferences a longword
  pointer (`addr = r32(R[n])`) and the register **always advances by 4** regardless
  of `nb`. With `reg == PC` (`0x9F`) it is absolute: the 32-bit address is inline.
- **Displacement modes (A–F).** The displacement width comes from the *mode*, not
  the operand type: `dn = (mode>>1)==5 ? 1 : (mode>>1)==6 ? 2 : 4` gives byte
  (A/B), word (C/D), long (E/F). It is sign-extended and added to `R[reg]`, or to
  `*pc` when `reg == PC` (PC-relative). Odd modes (B/D/F) add one indirection
  `ea = r32(ea)`. The `switch`'s `default` `die()`s "bad addressing mode" as a
  guard, though a 4-bit nibble can never reach it.

### 5.6 Float short literals (modes 0–3, F/D/G/H)

A short literal for a floating type is not the integer 0..63; it is a compact
encoding of a small positive float. The decoder rebuilds the *first longword* of
the operand's float format from the 6-bit field (`frac = spec & 7`, `exp =
(spec>>3) & 7`), leaving the rest of the fraction (and `val2..val4`) zero. Per the
source comment, the literal is `exp<5:3>:frac<2:0>` denoting the positive value
`(1 + frac/8) * 2^(exp - 1)`, and "every VAX float format keeps the
sign/exponent/high-fraction in the first longword," so only that longword differs
by type:

| type | exponent | bias | `o->val` built | fraction bits |
|---|---|---:|---|---|
| F, D | 8-bit | 128 | `((exp+128) << 7) \| (frac << 4)` | `<6:4>` |
| G | 11-bit | 1024 | `((exp+1024) << 4) \| (frac << 1)` | `<3:1>` |
| H | 15-bit | 16384 | `(exp+16384) \| (frac << 29)` | word1 `<15:13>` |

The sign is always 0 (positive), so no sign bit is set. These layouts match
`vaxfp.h`'s `vfp_unpack_f`/`_d`/`_g` and `hfp_unpack`, so a float short literal
decodes bit-identically to a memory/register float of the same value. Any change
to the softfloat unpackers must be mirrored here. F and D share one layout because
their first longword is identical (D just carries more fraction in the following
longwords, all zero for a literal).

### 5.7 Loading multi-longword values

Where the decoder loads a value, it uses `loadn` / `r32`:

```c
static uint32_t loadn(uint32_t a, int nb) {          /* 1/2/4-byte load */
    return nb==1 ? rb(a) : nb==2 ? r16(a) : r32(a);
}
```

`loadn` handles at most a longword; wider types are loaded a longword at a time.
How much gets loaded depends on which mode resolved the operand:

- **Register (mode 5):** loads `val` from `R[reg]`, and for `nb >= 8` `val2` from
  `R[reg+1]`, and for `nb >= 16` `val3`/`val4` from `R[reg+2]`/`R[reg+3]` (all
  `& 15`). Full width.
- **Immediate (`0x8F`):** loads `val = loadn(*pc, nb<8?nb:4)`, then `val2` at
  `+4` for `nb >= 8`, and `val3`/`val4` at `+8`/`+12` for `nb >= 16`. Full width.
- **Indexed (mode 4):** after computing the indexed address, reloads `val` and, for
  `nb >= 8`, `val2` at `+4`, and for `nb >= 16`, `val3`/`val4` at `+8`/`+12`. Full
  width. (The recursive base decode also loaded a value at the *un-indexed*
  address; the reload at the indexed address overrides it.)
- **General memory (modes 6,7,8≠PC,9,A–F):** the shared tail loads
  `val = loadn(o->addr, nb<8?nb:4)`, then `val2` at `+4` for `nb >= 8` and
  `val3`/`val4` at `+8`/`+12` for `nb == 16`:

  ```c
  if (access == ACCR || access == ACCM) {
      o->val = loadn(o->addr, nb < 8 ? nb : 4);
      if (nb >= 8)  o->val2 = r32(o->addr + 4);   /* D/G/Q: second longword */
      if (nb == 16) {                             /* H_floating / octaword */
          o->val3 = r32(o->addr + 8);
          o->val4 = r32(o->addr + 12);
      }
  }
  ```

  Full width, matching the register, immediate, and indexed paths. This tail was
  once asymmetric — it loaded `val2` only for `nb == 8`, so a bare-memory
  H-floating / octaword read operand was truncated to its low longword while the
  other paths loaded all four. That is fixed (`apsim_core.c`; regression test
  `tests/hmemop.s`); all four paths now load the full value. See how the FP core
  consumes `val..val4` (`hfp_op`, `vfp_op_g`) in
  [03](03-floating-point-vector.md).

### 5.8 Indexed mode in detail (mode 4)

```c
if (mode == 4) {
    int ireg = reg;                    /* the index register Rx */
    struct opnd base;
    decode_opnd(pc, access, type, &base);  /* the base specifier that follows */
    base.addr += R[ireg] * nb;             /* scale the index by operand size */
    *o = base;
    if (!o->isreg) { ... reload val..val4 at the indexed addr ... }
    return;
}
```

Mode 4 says "index by `R[x]`"; the *base* operand is the next specifier, decoded
recursively with the same access class and type. The index register's value is
scaled by `nb` (the VAX scales an index by the instruction's inherent operand
size) and added to the base's effective address. This recursion is why an
addressing mode like `disp(Rn)[Rx]` composes cleanly: mode 4 handles the `[Rx]`,
the recursion handles `disp(Rn)`. If the base resolves to a register (illegal on
real hardware for an indexed operand), the reload is skipped and the value is
whatever the recursive register load produced.

### 5.9 Storing results

The instruction implementations write results back through three helpers, chosen
by width:

| helper | width | register form | memory form |
|---|---|---|---|
| `store_opnd(o, type, v)` | 1/2/4 | byte/word **merge** into `R[reg]` low bits (upper bits preserved); longword full write | `storen(addr, nb, v)` |
| `store_opnd_q(o, lo, hi)` | 8 | `R[reg]`, `R[reg+1]` | `w32(addr)`, `w32(addr+4)` |
| `store_opnd_o(o, v0..v3)` | 16 | `R[reg..reg+3]` | `w32` at `addr,+4,+8,+12` |

The register byte/word merge is VAX-correct: a byte MOV to a register changes only
`R[reg]<7:0>` and leaves the upper 24 bits intact
(`R[reg] = (R[reg] & ~0xffu) | (v & 0xff)`). `storen` is the store dual of
`loadn`, handling 1/2/4-byte writes; quad and octaword go through `store_opnd_q` /
`store_opnd_o`.

### 5.10 Bit-field bases

The variable-bit-field instructions (`bbc`/`bbs`, `extv`/`extzv`, `insv`, `cmpv`,
`ffs`, …) take a *base* operand (`ACCR+TYPB`, class "vb") that can be **either a
register or memory** — `bbc $1,r2` tests a bit *inside* `r2`. The decoder treats it
like any other read operand; `field_bit`/`field_setbit`/`field_extract`
(implemented in [02](02-instruction-set.md)) resolve the register-vs-memory
distinction by branching on `o->isreg` (a register field spills into `reg+1` for
bit positions ≥ 32; a memory field lives at `o->addr`). The comment in
`apsim_core.c:field_bit` records this as "the first non-obvious emulation bug": a
naive memory-only reading dereferenced a garbage address.

---

## 6. `Optab`: built from the assembler's own tables

The signature descriptors the loop reads come from `Optab`, and `Optab` is built —
at startup, once — from the *same* instruction tables the project's assembler
(`as`) and disassembler (`das`) use. This is the design's key economy: the
emulator and the assembler agree on operand counts, access classes, and data types
**by construction**, because they read one source.

### 6.1 The shared source

`vaxisa.h` (in `../common/`, included only by `apsim_core.c`) defines the model:

```c
struct rawop { char *name; int opcode, nargs, a[6]; };
#define OP(name,opcode,nargs,a1,a2,a3,a4,a5,a6) \
        {name,opcode,nargs,{a1,a2,a3,a4,a5,a6}}
static struct rawop Rawops[] = {
#include "instrs"       /* the tape-faithful 4.1 as/instrs table */
#include "instrs.esc"   /* G/H (ESCD), octaword, vector, bugcheck, self-relative queues */
};
```

`../common/instrs` is the 1980 4.1BSD assembler's opcode table, kept **byte-verbatim
to the tape**. Each line is an `OP(...)` array-initializer element:

```
OP("addl2",0xc0,2,ACCR+TYPL,ACCM+TYPL,0,0,0,0),
OP("movc3",0x28,3,ACCR+TYPW,ACCA+TYPB,ACCA+TYPB,0,0,0),
OP("acbl",0xf1,4,ACCR+TYPL,ACCR+TYPL,ACCM+TYPL,ACCB+TYPW,0,0),
```

Each operand slot packs an access class and a data type into one byte
(`ACCR+TYPL`, etc.). The access bits sit at `<6:3>` (`ACCR=1<<3`, `ACCW=2<<3`,
`ACCB=4<<3`, `ACCA=8<<3`; `ACCM=ACCR|ACCW`), the type in `<2:0>`
(`TYPB..TYPH = 0..7`). `ACCESSMASK` and `TYPMASK` (§5.2) unpack them. `instrs.esc`
holds the post-4.1 additions (G/H floating, octaword, the interlocked
self-relative queues, bugcheck, and the vector ISA) as `0x100|byte` / `0x200|byte`
elements, kept separate so `instrs` stays a faithful copy of the original tape.

### 6.2 `struct opdef` and `initoptab`

```c
struct opdef { char *name; int nargs; unsigned char argt[6]; int seen; };
static struct opdef Optab[768];   /* 0x000-0x0ff base | 0x100-0x1ff ESCD | 0x200-0x2ff ESCF */
```

`initoptab` (`vaxisa.h`) folds `Rawops[]` into `Optab[]` keyed by opcode:

```c
for (i = 0; i < n; i++) {
    int oc = Rawops[i].opcode;
    if (oc < 0 || oc > 767 || Optab[oc].seen) continue;   /* first line wins */
    Optab[oc].name  = Rawops[i].name;
    Optab[oc].nargs = Rawops[i].nargs;
    for (k = 0; k < 6; k++) Optab[oc].argt[k] = Rawops[i].a[k];
    Optab[oc].seen = 1;
}
```

The `seen` flag serves double duty: it is both "this opcode is populated" (checked
by `exec`, §4.4) and "already claimed" — so when several mnemonics share one
opcode byte (`clrl`/`clrq`, `movad`/`movaq`, and the octaword aliases that are
machine-identical to quad/H forms), the **first line for that byte wins** and later
duplicates are skipped. The three-plane 768-entry dimension matches the
`0x100`/`0x200` escape folding of §4.3.

`Optab`, `initoptab`, and `Rawops` are all `static` in `vaxisa.h`, and
`apsim_core.c` is the only unit that includes it — so `Optab` is a single instance
with no link-time coupling. It is materialised once from `core_init`
(`apsim_core.c:core_init`), called from `main()` at startup, which is just a
wrapper around `initoptab` (the latter being static to the header).

### 6.3 The one deliberate divergence: the `mnegw` fix

`initoptab` ends with a single correction the comment documents at length:

```c
Optab[0xae].argt[1] = (Optab[0xae].argt[1] & ACCESSMASK) | TYPW;
```

The 1980 `as/instrs` table has a transcription typo: `mnegw` (0xae) declares its
destination `ACCW+TYPL` instead of `ACCW+TYPW`. It is **benign for `as`/`das`** —
the operand type never affects assembled bytes or the disassembled form, because
the VAX scales an indexed operand by the instruction's inherent size at run time,
not from any encoded field — so `instrs` is left byte-faithful to the tape. But a
*simulator* uses that type as the index scale `nb` (§5.2/§5.8): `TYPL` makes
`mnegw $1,base[rx]` stride by 4 instead of 2, walking off the end of a word array
(this actually corrupted `rogue`'s curses initialisation). The fix is applied here,
in the shared table at load time, rather than editing `instrs`, and `das/sweep.sh`
verifies it is output-neutral for the disassembler. It is a good example of the
tension the shared table resolves: one source, but the simulator needs a datum
(operand width as index scale) that the assembler is indifferent to.

### 6.4 Why sharing matters

Because `exec` and `decode_opnd` read operand counts, access classes, and data
types entirely from `Optab`, and `Optab` is built from the assembler's tables, the
emulator cannot silently disagree with the assembler about an instruction's shape:
add an instruction to `instrs`/`instrs.esc` and `as`, `das`, and `apsim` all pick
it up. The `exec` implementations then deal only in *already-decoded* values and
targets, never re-parsing encodings. This data-driven split — one generic decoder,
table-supplied signatures, per-opcode implementations — keeps the interpreter small
relative to the VAX instruction set, and continues in [02](02-instruction-set.md).

---

## See also

- [02](02-instruction-set.md) — what the `exec` `switch` does with the decoded
  operands. [03](03-floating-point-vector.md) — `fp_dispatch` and how F/D/G/H
  operands are consumed from `val..val4`. [06](06-lwp-gil-threads.md) — why
  `R[]`/`CC_*` are `__thread`, and the preemption tick. [10](10-build-and-testing.md)
  — the `-fwrapv`/`-fno-strict-aliasing`/`-pthread` requirements behind §2.1 and
  the `APSIM_OPCOV` tooling.
