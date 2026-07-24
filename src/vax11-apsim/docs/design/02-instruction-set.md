# 02 — Instruction set implementation

This document describes how `vax11-apsim` implements the **non-floating** VAX
instruction set: integer arithmetic/logical/shift, the CISC
string/decimal/bit-field/queue instructions, control flow, the
`calls`/`callg`/`ret` procedure-call frames, packed decimal, and `editpc`.
Floating point and the vector unit are [03](03-floating-point-vector.md); the
memory model, the register file, and the operand decoder that feeds every
instruction here are [01](01-guest-machine.md).

The two source files are:

- `apsim_core.c:exec` — the fetch/decode/execute loop. Its body is one giant
  `switch (op)` (starting near line 835) with one `case` per opcode. Every
  instruction implementation in sections 1–6 and the packed-decimal ops of
  section 8 live there.
- `apsim_call.c` — the call-frame builder (`do_call`/`do_ret`), the integer
  condition-code helpers (`setNZ`/`sext64`/`maskby`), and the packed-decimal +
  `editpc` primitives (section 7 and section 8).

Assume you have read [00](00-overview.md) and [01](01-guest-machine.md). This
doc takes for granted that **operands already arrive decoded**: by the time a
`case` runs, `exec` has called `decode_opnd` once per operand and filled a
`struct opnd ops[i]` (fields: `isreg`/`reg`, `addr` = effective address,
`val`/`val2` = loaded low/high words, `lit` = was-a-literal). So a read/modify
operand shows up as `ops[i].val` (and `.val2` for a quad); a write/modify target
is written back through `store_opnd(&ops[i], type, v)`, which knows whether the
target is register or memory; a branch-displacement operand (access class
`ACCB`) shows up as a fully-resolved target in `ops[i].addr`. This is why the
instruction bodies are so short — they never touch addressing modes, only loaded
values and pre-computed targets.

`exec` also records the *dominant* data type in the local `type`, taken from
operand 0 (`if (i == 0) type = t;`). The width-agnostic cases (e.g.
`addl2`/`addw2`/`addb2` share one `case` group) key off this `type`.

## 0. Cross-cutting mechanics

### 0.1 Condition codes are four thread-local ints

`CC_N`, `CC_Z`, `CC_V`, `CC_C` are `_Thread_local int` (declared in `apsim.h`,
one set per LWP). They are the VAX PSW's N/Z/V/C. Every instruction that
affects the codes sets some subset of these four directly; there is no packed
PSW word maintained during execution (the rare `movpsl`/`bispsw`/`bicpsw`
synthesize one on demand — section 6.6). Because they are per-LWP thread-locals,
a "context switch" between guest threads carries the codes for free.

### 0.2 The integer condition-code helpers (`apsim_call.c`)

Four helpers do the arithmetic every integer op needs:

```c
void    setNZ(int32_t v)        { CC_N = v < 0; CC_Z = v == 0; }
int64_t sext64(uint32_t v, int type)   /* sign-extend by width to 64 bits */
uint32_t maskby(uint32_t v, int type)  /* zero-extend / truncate to the type width */
```

plus a fifth in `apsim_core.c` for the logical results:

```c
static void cc_logical(uint32_t r, int type) {
    CC_N = (sext(r, type) < 0);   /* sign bit of the type-width result */
    CC_Z = (maskby(r, type) == 0);
    CC_V = 0;
}
```

`sext(v, type)` (in `apsim_core.c`) is the 32-bit sibling of `sext64`: it
sign-extends a loaded operand of the given width to `int32_t`. `tybytes(type)`
(from `common/vaxisa.h`, table `{1,2,4,8,4,8,8,16}`) gives the width in bytes;
`8 * tybytes(type)` is the bit width used in the carry computations below.

### 0.3 The `int64_t`-intermediate technique for N/Z/V/C

The integer ALU shares one idiom, used verbatim by add/sub/inc/dec/mneg/adwc/
sbwc/mul. Do the operation in a **64-bit signed intermediate**, then derive the
codes by comparing that intermediate against what fits in the operand width:

```c
int64_t a = sext64(ops[1].val, type),   /* both inputs sign-extended to 64 */
        b = sext64(ops[0].val, type),
        r = a + b;                       /* exact, no host overflow */
store_opnd(&ops[1], type, (uint32_t)r); /* low bits are the result */
setNZ(sext((uint32_t)r, type));         /* N,Z from the type-width result */
CC_V = (sext64((uint32_t)r, type) != r);/* V: the truncated-then-re-extended
                                         *    result differs from the exact one
                                         *    => it did not fit the type */
CC_C = ((uint64_t)maskby(a, type) + (uint64_t)maskby(b, type))
       >> (8 * tybytes(type));          /* C: carry out of the type's MSB */
```

The two derivations are the heart of it:

- **V (overflow)** — set when the exact signed result does not fit the width.
  `(uint32_t)r` truncates to the width and `sext64(...)` re-widens it as signed;
  if that round-trip changed the value, a signed overflow was lost, so `V = 1`.
  Computed identically for add, sub, inc, dec, mneg, and extended-precision
  add/sub.
- **C (carry / borrow)** — defined on the *unsigned* interpretation. For **add**,
  `C` is the carry out of the top bit (sum the zero-extended operands as
  `uint64_t`, shift right by the width). For **subtract**, the VAX sets `C` on a
  *borrow*, so the code uses the predicate `maskby(a) < maskby(b)`.

Doing the math in `int64_t` means the host never overflows (which is UB for
signed types) and the VAX's N/Z/V/C fall out by inspection. Every ALU case below
is a variation on this template; the doc points out only where a case *deviates*.

### 0.4 The fault convention (`raise_fault`)

Several instructions can fault: an illegal/privileged opcode, `bpt`, a divide by
zero. They all funnel through `raise_fault(gsig)` (`apsim_lwp.c`), where `gsig`
is a **guest BSD signal number** — 4 = SIGILL, 5 = SIGTRAP, 8 = SIGFPE (see the
`sig_g2h` table in `apsim_signal.c`). `raise_fault` returns:

- **1** if a guest handler is installed for that signal (or the process is being
  traced): it marks the signal pending and the caller **aborts the current
  instruction** (`R[PC] = opc_pc; break;` — back the PC up to the faulting
  instruction so the handler sees the right `si_addr`, then let the main loop
  deliver the signal between instructions).
- **0** if there is no handler: the caller then `die()`s with a diagnostic.
  This is deliberate — genuine emulation gaps (an unimplemented opcode) stay
  visible instead of being silently swallowed.

You will see the pattern `if (raise_fault(4)) { R[PC] = opc_pc; break; }
die(...)` throughout the `switch`.

---

## 1. Integer ALU

### 1.1 Add and subtract (2- and 3-operand)

| mnemonic | opcodes (B/W/L) | form | result target |
|---|---|---|---|
| `add*2` | `0x80`/`0xa0`/`0xc0` | `dst += src` | `ops[1]` |
| `add*3` | `0x81`/`0xa1`/`0xc1` | `sum = a + b` | `ops[2]` |
| `sub*2` | `0x82`/`0xa2`/`0xc2` | `dst -= src` | `ops[1]` |
| `sub*3` | `0x83`/`0xa3`/`0xc3` | `dif = min − sub` | `ops[2]` |

All four use the section-0.3 template. Note the operand order for the
2-operand forms: `add*2 dst,src` computes `ops[1] + ops[0]` (the VAX
`addl2 src, dst` reads `src` first, `dst` second, so `ops[0]=src`,
`ops[1]=dst`). For subtract, `sub*2 src, dst` is `dst = dst − src`, i.e.
`a = ops[1]`, `b = ops[0]`, `r = a − b`; for `sub*3 subtrahend, minuend, diff`
it is `r = ops[1] − ops[0]`. C is a *borrow* (`maskby(a) < maskby(b)`), V is the
64-bit-doesn't-fit test.

### 1.2 Add/subtract with carry: `adwc` / `sbwc`

`adwc` (`0xd8`) and `sbwc` (`0xd9`) are **longword only** and fold the current
`CC_C` into the operation:

```c
adwc:  r = a + b + c;   CC_C = (maskby(a) + maskby(b) + c) >> 32;
sbwc:  r = a - b - c;   CC_C = (maskby(a) < maskby(b) + c);
```

with `c = CC_C ? 1 : 0` and `a = ops[1]`, `b = ops[0]`. These are the primitives
libc uses for multi-precision (>32-bit) integer add/subtract: a chain of
`addl2`/`adwc` propagates carry across longwords. N/Z/V are derived exactly as
in section 0.3.

### 1.3 `adawi` — interlocked add word

`adawi` (`0x58`) adds a word `src` into a word `dst` (`ops[1]`). apsim is a
uniprocessor user-mode simulator, so the interlock is a no-op; the arithmetic is
a plain 16-bit add with `V = ((int16_t)r != r)` and `C` the carry out of bit 15.

### 1.4 Multiply and divide

| mnemonic | opcodes | notes |
|---|---|---|
| `mul*2` | `0x84`/`0xa4`/`0xc4` | `dst *= src` |
| `mul*3` | `0x85`/`0xa5`/`0xc5` | `prod = a * b` |
| `div*2` | `0x86`/`0xa6`/`0xc6` | `dst /= src` |
| `div*3` | `0x87`/`0xa7`/`0xc7` | `quo = a / b` |

**Multiply** forms the product in a 64-bit intermediate
(`int64_t r = sext64(...) * sext64(...)`), stores the low bits, and sets
`V = (sext64((uint32_t)r, type) != r)` (the product overflowed the type) and
`C = 0`. Same overflow test as add; the wide product means the host multiply
never overflows.

**Divide** does *not* use a 64-bit intermediate — it works in `int32_t` — but it
carries two important guards:

1. **Divide by zero.** `if (b == 0)` calls `raise_fault(8)` (SIGFPE). With a
   handler it aborts; without, it falls through setting `CC_V = 1` and leaves
   the destination unwritten.
2. **`INT_MIN / -1`.** The quotient `0x80000000 / -1` is `+2147483648`, which is
   unrepresentable in 32 bits and — critically — would raise a **host `SIGFPE`**
   on x86 if handed to the hardware divide. The code detects
   `b == -1 && a == (int32_t)0x80000000` and short-circuits: it stores `a`
   unchanged, sets N/Z from `a`, sets `CC_V = 1` (VAX integer overflow), `C = 0`,
   and never performs the host division. This is one of the small number of
   places where a host trap has to be pre-empted by an explicit guard.

On the normal path `V = 0`, `C = 0`.

### 1.5 Extended multiply/divide: `emul` / `ediv`

`emul` (`0x7a`) computes `mulr * muld + addend` (all longwords) as a 64-bit
signed product-plus-addend and stores the quadword result (`store_opnd_q`).
N/Z from the 64-bit value, V = C = 0.

`ediv` (`0x7b`) is the inverse: a **64-bit dividend** (assembled from the quad
operand `ops[1]`, `(val2<<32)|val`) divided by a 32-bit divisor, producing a
32-bit quotient (`ops[2]`) and 32-bit remainder (`ops[3]`). It carries the same
two guards as scalar divide — `dvr == 0` → `raise_fault(8)`, and
`dvr == -1 && dvd == INT64_MIN` → set `V`, avoid the host trap — and additionally
sets `CC_V` when the quotient does not fit 32 bits
(`q < INT32_MIN || q > INT32_MAX`).

### 1.6 Logical: `bis` / `bic` / `xor` / `bit` / `mcom` / `mneg`

| mnemonic | opcodes | operation | CC |
|---|---|---|---|
| `bis*2/3` (OR) | `0x88`/`0xa8`/`0xc8`, `0x89`/`0xa9`/`0xc9` | `r = a \| b` | `cc_logical` |
| `bic*2/3` (AND NOT) | `0x8a`/`0xaa`/`0xca`, `0x8b`/`0xab`/`0xcb` | `r = dst & ~src` | `cc_logical` |
| `xor*2/3` | `0x8c`/`0xac`/`0xcc`, `0x8d`/`0xad`/`0xcd` | `r = a ^ b` | `cc_logical` |
| `bit*` (test) | `0x93`/`0xb3`/`0xd3` | `r = a & b`, **no store** | `cc_logical` |
| `mcom*` | `0x92`/`0xb2`/`0xd2` | `r = ~src` | `cc_logical` |
| `mneg*` | `0x8e`/`0xae`/`0xce` | `r = −src` | see below |

All the pure-logical ops use `cc_logical` (N = sign bit of the width-result,
Z = width-result zero, V = 0) and leave C untouched. `bit*` is `bic`/`bis`
without the store: it computes the AND only for its side effect on N/Z.

`mneg*` is arithmetic negation and therefore uses the ALU template:
`r = -sext64(src)`, N/Z/V as usual, and `C = (maskby(r) != 0)` — the VAX rule
that MNEG sets carry when the result is nonzero.

### 1.7 Increment / decrement

`inc*` (`0x96`/`0xb6`/`0xd6`) and `dec*` (`0x97`/`0xb7`/`0xd7`) are add-1 /
sub-1 on a modify operand, with the ALU template for N/Z/V. Their carry rules
match `add`/`sub` specialized to the constant 1:

- `inc*`: `C = (maskby(r) == 0)` — a carry out means the width-result wrapped to
  zero (`0xff + 1 → 0x00`).
- `dec*`: `C = (maskby(a) == 0)` — a borrow occurs exactly when the operand was
  zero before the decrement.

### 1.8 Compare and test

`cmp*` (`0x91`/`0xb1`/`0xd1`) compares `src1` (`ops[0]`) against `src2`
(`ops[1]`) without storing, setting both signed and unsigned relations:

```c
CC_N = (a < b);                               /* signed src1 < src2 */
CC_Z = (a == b);
CC_V = 0;
CC_C = (maskby(ops[0]) < maskby(ops[1]));     /* unsigned src1 < src2 */
```

So after `cmpl`, `blss`/`bgtr` read N/Z (signed) and `blssu`/`bgtru` read C/Z
(unsigned) — the two families of conditional branch (section 5.1) exist precisely
because `cmp` records both.

`tst*` (`0x95`/`0xb5`/`0xd5`) is `cmp` against zero: `setNZ(sext(src))`,
`V = C = 0`.

### 1.9 Shift and rotate

`ashl` (`0x78`, longword) and `ashq` (`0x79`, quadword) are **arithmetic**
shifts by a signed byte count (positive = left, negative = right). Two
correctness points the code comments call out:

- **UB avoidance.** A left shift is done through an *unsigned* value
  (`(uint32_t)s << cnt`), because shifting a negative signed value left is
  undefined in C. A right shift uses the signed `>>` (which is an arithmetic
  shift on the platforms apsim targets). Counts at or beyond the width are
  special-cased (`cnt >= 32 → 0`; `cnt <= -32 →` all-sign-bits) rather than
  executing an out-of-range host shift (also UB).
- **V on left-shift overflow.** `ashl`/`ashq` always clear `C`. `V` is set only
  for a *left* shift that loses significant bits — i.e. when the result cannot
  be shifted back to the original: `CC_V = ((r >> cnt) != s)` for an in-range
  left shift, `(s != 0)` for a count ≥ width, and `0` for any right shift or
  zero count. (Consult the current source; this V rule is stated inline at the
  `ashl` case.)

`rotl` (`0x9c`) rotates a longword left by `count mod 32` (the count is
normalized `(((int8_t)c % 32) + 32) % 32` so a negative count rotates the other
way). N/Z from the result, V = C = 0.

### 1.10 Integer converts and zero/sign extends

The converts move between byte/word/long, either sign-extending (widening),
zero-extending (`movz`), or truncating (narrowing with an overflow check):

| mnemonic | opcode | operation | V |
|---|---|---|---|
| `cvtbl` | `0x98` | byte→long, sign-extend | 0 |
| `cvtbw` | `0x99` | byte→word, sign-extend | 0 |
| `cvtwl` | `0x32` | word→long, sign-extend | 0 |
| `cvtwb` | `0x33` | word→byte, truncate | `(int8_t)s != s` |
| `cvtlb` | `0xf6` | long→byte, truncate | `(int8_t)s != s` |
| `cvtlw` | `0xf7` | long→word, truncate | `(int16_t)s != s` |
| `movzbl` | `0x9a` | byte→long, **zero**-extend | 0 |
| `movzbw` | `0x9b` | byte→word, zero-extend | 0 |
| `movzwl` | `0x3c` | word→long, zero-extend | 0 |

Widening converts and all `movz` set `V = 0` (no information can be lost).
Narrowing converts set `V` when the value did not fit the smaller type (the
`(int8_t)s != s` idiom, the same "round-trip changed it" test as the ALU
overflow). All set N/Z from the stored (narrower) result.

### 1.11 Move / clear / move-address / push

- `mov*` (`0x90`/`0xb0`/`0xd0`) copies with `cc_logical` (N/Z from the value,
  V = 0, C untouched). `movq` (`0x7d`) copies a quadword via `store_opnd_q` and
  sets N from the high longword's sign, Z from both longwords zero.
- `clr*` (`0x94`/`0xb4`/`0xd4`, `clrq` `0x7c`) stores 0 and sets N = 0, Z = 1,
  V = 0.
- `mova*` (`movab 0x9e`, `movaw 0x3e`, `moval/movad 0xde`, `movaq 0x7e`) stores
  the *effective address* of operand 0 (`ops[0].addr`) as a longword —
  `cc_logical(addr, TYPL)`. `pusha*` (`0x9f`/`0x3f`/`0xdf`/`0x7f`) is the same
  address pushed onto the stack (`SP -= 4; w32(SP, addr)`).
- `pushl` (`0xdd`) pushes a longword value; `cc_logical` on it.

## 2. CISC character-string instructions

These operate on byte strings in guest memory and, per the VAX spec, **use
R0–R5 as working/completion registers**. apsim leaves the architecturally
specified completion values in R0–R5 because guest code depends on them: the
comment at `movc3` records that 4.xBSD `doprnt` explicitly relies on "movcx
gobbles registers" and reads `r1`/`r3`/`r5` afterward — getting them wrong fed
`doprnt`'s `%f` layout a garbage destination pointer.

### 2.1 Move / translate

`movc3` (`0x28`, `len, src, dst`) copies `len` bytes. **Overlap is handled**:
the VAX guarantees the result is as if the source were fully read before any
store, so when `dst` overlaps *above* `src` the copy runs backwards
(`for (k = len; k-- > 0;)`); otherwise forwards. The comment records the bug this
fixed: a naive forward loop corrupted bzip2's move-to-front list (`"abc"`
round-tripping as `"aac"`) because NetBSD's `memmove` is just chunked `movc3`
leaning on this guarantee.

`movc5` (`0x2c`, `srclen, src, fill, dstlen, dst`) copies `min(srclen,dstlen)`
bytes and pads the destination tail with `fill` if longer / truncates if shorter,
with the same overlap handling for the moved portion.

`movtc` (`0x2e`, `srclen, src, fill, tbl, dstlen, dst`) is `movc5` with each
source byte translated through a 256-entry table (`tbl[src[k]]`). `movtuc`
(`0x2f`, `srclen, src, esc, tbl, dstlen, dst`) translates until source or
destination is exhausted **or** a translated byte equals the `esc` byte — that
byte is *not* stored, and `V` is set to flag the early stop. (grep uses `movtuc`
for its fast character scan.)

### 2.2 Compare / search

`cmpc3` (`0x29`, `len, s1, s2`) and `cmpc5` (`0x2d`, `len1, s1, fill, len2, s2`)
compare byte strings; `cmpc5` fills the shorter string's tail with `fill` up to
the longer length. N/Z come from the first differing byte's signed difference.

`locc` (`0x3a`, `char, len, addr`) finds the first byte equal to `char`; `skpc`
(`0x3b`) finds the first byte *not* equal. `scanc` (`0x2a`) / `spanc` (`0x2b`)
(`len, addr, tbl, mask`) scan while `(tbl[c] & mask)` is respectively zero /
nonzero — `scanc` stops at the first byte whose table entry has a masked bit set,
`spanc` at the first that does not.

`matchc` (`0x39`, `objlen, obj, srclen, src`) is substring search: it finds `obj`
within `src`. An empty object matches at the start. `Z = 1` on a match.

### 2.3 Completion-register and condition-code summary

R2/R4 are 0 for most of these unless noted; the table gives the architecturally
required values apsim leaves. `k` is the loop index at exit (the count consumed).

| instr | opc | R0 | R1 | R2 | R3 | R4 | R5 | N | Z | V | C |
|---|---|---|---|---|---|---|---|---|---|---|---|
| `movc3` | 28 | 0 | src+len | 0 | dst+len | 0 | 0 | 0 | 1 | 0 | 0 |
| `movc5` | 2c | max(sl−dl,0) | src+min(sl,dl) | 0 | dst+dl | 0 | 0 | 0 | sl==dl | 0 | sl<dl |
| `cmpc3` | 29 | len−k | s1+k | len−k | s2+k | — | — | d<0 | d==0 | 0 | 0 |
| `cmpc5` | 2d | l1>k?l1−k:0 | s1+min(k,l1) | l2>k?l2−k:0 | s2+min(k,l2) | — | — | d<0 | d==0 | 0 | 0 |
| `locc` | 3a | len−k | addr+k | — | — | — | — | ‡ | k==len | ‡ | ‡ |
| `skpc` | 3b | len−k | addr+k | — | — | — | — | ‡ | k==len | ‡ | ‡ |
| `scanc` | 2a | len−k | addr+k | 0 | tbl | — | — | 0 | k==len | 0 | 0 |
| `spanc` | 2b | len−k | addr+k | 0 | tbl | — | — | 0 | k==len | 0 | 0 |
| `matchc`(hit) | 39 | 0 | obj+ol | sl−(i+ol) | src+i+ol | — | — | 0 | 1 | 0 | 0 |
| `matchc`(miss) | 39 | ol | obj | 0 | src+sl | — | — | 0 | 0 | 0 | 0 |
| `movtc` | 2e | max(sl−dl,0) | src+min(sl,dl) | 0 | tbl | 0 | dst+dl | 0 | sl==dl | 0 | sl<dl |
| `movtuc` | 2f | sl−i | src+i | 0 | tbl | 0 | dst+j | 0 | R0==0 | escaped | 0 |

`d` is the signed byte difference at the first mismatch (0 if the strings are
equal). `‡` — **known simplification**: apsim's `locc`/`skpc` write only `CC_Z`
and leave N/V/C untouched; a real VAX clears N/V/C as well. This is harmless in
practice (guest code branches on Z) but is a deviation to be aware of. Likewise
`movc5` sets `N = 0` where a strict VAX would set N from the srclen/dstlen
comparison (which equals C here anyway).

### 2.4 `crc`

`crc` (`0x0b`, `tbl, inicrc, strlen, stream`) computes a 32-bit CRC by the
standard nibble-table method (two 4-bit steps per byte through the 16-entry
longword table). It leaves the CRC in R0 (and sets N/Z from it), R3 = stream+len.

## 3. Bit-field instructions

VAX variable-length bit fields are addressed by a **(position, size, base)**
triple: `size` bits (0..32, a byte operand) starting `position` bits from the
`base`. The base operand has access class "field" (`.vb`): if it decodes to a
register, the field lives *inside* that register (spilling into `reg+1` for
positions ≥ 32); otherwise it lives in memory. Three helpers implement this
(`apsim_core.c`):

```c
field_bit(o, pos)      /* read bit `pos` of the field base */
field_setbit(o, pos, v)/* write bit `pos` of the field base */
field_extract(o, pos, size) /* assemble `size` bits into a uint32_t */
```

`field_bit` branches on `o->isreg`: register base uses
`R[(reg + (pos>>5)) & 15] >> (pos&31)`; memory base uses
`rb(addr + (pos>>3)) >> (pos&7)`. The comment flags this as "the first
non-obvious emulation bug": `bbc $1,r2` tests a bit *inside r2*, and an early
memory-only implementation dereferenced a garbage address and hung stdio's
buffer-drain loop.

### 3.1 The size == 32 / size > 32 clamp

Field size is a byte 0..32 where **32 means the whole longword**. The obvious
`size & 0x1f` mask is wrong — it folds 32 → 0 — which broke every full-longword
extract (pcc emits `extzv $0,$32,...` for a plain `(unsigned)` cast). The code
instead keeps the raw byte, clamps `if (size > 32) size = 32`, extracts with a
`for` loop (never `1u << 32`, which is UB), and skips sign-extension when
`size == 32` (the value already fills the longword).

### 3.2 The instructions

| mnemonic | opcode | operands | operation |
|---|---|---|---|
| `extv` | `0xee` | `pos, size, base, dst` | signed extract (sign-extend from bit `size−1`) |
| `extzv` | `0xef` | `pos, size, base, dst` | zero-extended extract |
| `insv` | `0xf0` | `src, pos, size, base` | insert low `size` bits of `src` into the field |
| `cmpv` | `0xec` | `pos, size, base, src` | signed extract, compare to `src` |
| `cmpzv` | `0xed` | `pos, size, base, src` | zero-extended extract, compare to `src` |
| `ffs` | `0xea` | `startpos, size, base, findpos` | find first **set** bit |
| `ffc` | `0xeb` | `startpos, size, base, findpos` | find first **clear** bit |

`extv`/`extzv` extract into `dst` and set N/Z from the (longword) result, V = C =
0; `extv` sign-extends when `0 < size < 32` and the top field bit is set.
`insv` writes the field bit-by-bit via `field_setbit` and touches no condition
codes. `cmpv`/`cmpzv` extract the field and compare it against `src`, setting N/Z
(signed) and C (unsigned) like `cmpl`.

`ffs`/`ffc` scan `size` bits from `startpos` for the first 1 (ffs) or 0 (ffc).
On a hit they store the found bit position in `findpos` and clear Z; on a miss
they store `startpos + size` (one past the field) and set Z. N = V = C = 0.
(Note the `extzv` case also carries an `APSIM_BFDBG` env-gated trace — the tool
used to corner the bzip2 `movc3` bug by proving the bit reader innocent byte by
byte.)

## 4. Queue instructions

VAX queues are doubly-linked lists. Each node's first two longwords are
`{forward, backward}` links. apsim implements both flavors.

### 4.1 Absolute queues: `insque` / `remque`

`insque` (`0x0e`, `entry, pred`) inserts `entry` after `pred`; links are
**absolute addresses**. The four link updates:

```c
succ = r32(p);           /* pred's current forward link           */
w32(e, succ);            /* entry.flink = succ                    */
w32(e + 4, p);           /* entry.blink = pred                    */
w32(succ + 4, e);        /* succ.blink  = entry                   */
w32(p, e);               /* pred.flink  = entry                   */
```

`Z` and `C` are set when the queue was empty before the insert (`succ == p`).

`remque` (`0x0f`, `entry, addr`) unlinks `entry` (splicing its predecessor and
successor) and returns its address in `addr`. `Z = (succ == pred)` (queue became
empty), `C = (e == succ)` (was already empty / removing the last).

### 4.2 Interlocked self-relative queues

`insqhi`/`insqti`/`remqhi`/`remqti` (`0x5c`/`0x5d`/`0x5e`/`0x5f`) use
**self-relative** links: each link is a *signed longword byte displacement from
the link's own address* (`target = self + disp`, mod 2³²). An empty header has
`header.forward == 0`. The comment records the key modeling decision: the
secondary interlock (header forward-link bit 0) is always free on this
uniprocessor user-mode sim, so the insert instructions always report `C = 0`
(never "interlock busy").

- `insqhi entry, header` (`0x5c`) — insert at head. `Z = (header.fwd == 0)`
  (queue *was* empty).
- `insqti entry, header` (`0x5d`) — insert at tail. `Z = (header.fwd == 0)`.
- `remqhi header, addr` (`0x5e`) — remove from head. If `header.fwd == 0` the
  queue is empty: `Z = 1, V = 1` and nothing is removed. Otherwise unlink the
  head node, return its address, and set `Z` when the queue is now empty
  (`r32(H) == 0`).
- `remqti header, addr` (`0x5f`) — remove from tail. If `r32(H) == 0` (empty):
  `Z = 1, V = 1`. Otherwise unlink the tail via the backward link and set `Z`
  when now empty.

The **`V` on an empty remove** is the architected way callers detect "nothing to
remove", and N is always 0.

## 5. Control flow

### 5.1 Conditional branches

Each conditional branch reads the condition codes and, if the condition holds,
sets `R[PC]` to the pre-computed byte-displacement target in `ops[0].addr` (the
`BRANCH(cond, tgt)` macro). The signed set reads N/Z (results of a signed `cmp`
or an arithmetic op); the unsigned set reads C/Z (results of an unsigned `cmp`);
the overflow/carry pair read V/C directly.

| mnemonic | opcode | branches if | family |
|---|---|---|---|
| `bneq`/`bnequ` | `0x12` | `!CC_Z` | equality |
| `beql`/`beqlu` | `0x13` | `CC_Z` | equality |
| `bgtr` | `0x14` | `!(CC_N \| CC_Z)` | signed |
| `bleq` | `0x15` | `CC_N \| CC_Z` | signed |
| `bgeq` | `0x18` | `!CC_N` | signed |
| `blss` | `0x19` | `CC_N` | signed |
| `bgtru` | `0x1a` | `!(CC_C \| CC_Z)` | unsigned |
| `blequ` | `0x1b` | `CC_C \| CC_Z` | unsigned |
| `bvc` | `0x1c` | `!CC_V` | overflow |
| `bvs` | `0x1d` | `CC_V` | overflow |
| `bgequ`/`bcc` | `0x1e` | `!CC_C` | carry/unsigned |
| `blssu`/`bcs` | `0x1f` | `CC_C` | carry/unsigned |

`beql`/`bneq` serve both signed and unsigned equality (Z is the same either way),
which is why they have no separate `...u` opcode.

### 5.2 Unconditional branch / jump

`brb` (`0x11`, byte disp), `brw` (`0x31`, word disp), and `jmp` (`0x17`, any
addressing mode) all just assign `R[PC] = ops[0].addr`. They set no condition
codes.

### 5.3 Loop primitives: `sob*` / `aob*`

These add or subtract one from an index and branch on the comparison, in a single
instruction — the classic counted-loop primitives:

| mnemonic | opcode | operands | modify | branches if |
|---|---|---|---|---|
| `sobgeq` | `0xf4` | `index, disp` | `index -= 1` | `index >= 0` |
| `sobgtr` | `0xf5` | `index, disp` | `index -= 1` | `index > 0` |
| `aoblss` | `0xf2` | `limit, index, disp` | `index += 1` | `index < limit` |
| `aobleq` | `0xf3` | `limit, index, disp` | `index += 1` | `index <= limit` |

**Known simplification:** apsim's `sob*`/`aob*` do *not* set condition codes —
they only modify the index and branch. A strict VAX updates N/Z/V from the
modified index. This is safe for compiler-generated loops (which use the built-in
branch, never the residual CC) but is a documented deviation.

### 5.4 Add-compare-and-branch: `acbb` / `acbw` / `acbl`

`acb*` (`0x9d`/`0x3d`/`0xf1`, `limit, add, index, disp`) adds `add` to `index`,
stores it back, and branches when the loop is not finished — using the *sign of
the step* to pick the comparison direction:

```c
idx = sext(index, t) + add;
store idx; setNZ(idx); CC_V = 0;
BRANCH(add >= 0 ? idx <= limit : idx >= limit, disp);
```

So a positive step continues while `index <= limit`; a negative step continues
while `index >= limit`. N/Z reflect the new index; **`V` is forced to 0** (a real
VAX sets V on the add overflowing — another minor deviation).

### 5.5 `case` dispatch

`caseb`/`casew`/`casel` (`0x8f`/`0xaf`/`0xcf`, `selector, base, limit`) implement
a jump table. The word-displacement table immediately follows the instruction in
the code stream (`tabbase = R[PC]` after operand decode). The index is
`selector − base` computed *unsigned*:

```c
idx = (uint32_t)(sel - base);
if (idx <= (uint32_t)limit) {              /* in range */
    int16_t d = (int16_t)r16(tabbase + 2*idx);  /* signed word displacement */
    R[PC] = tabbase + d;
} else {
    R[PC] = tabbase + 2*(limit + 1);       /* fall through past the table */
}
```

There are `limit + 1` word entries. An **out-of-range selector falls through**
to just past the table (the address of the `limit+1`-th word), which is where the
compiler places the default case. This is the exact VAX `casex` semantics — the
displacements are relative to the table base, not to the instruction.

### 5.6 `index` — subscript / bounds calculation

`index` (`0x0a`, `subscript, low, high, size, indexin, indexout`) computes the
address arithmetic for one dimension of a subscripted access:
`indexout = (indexin + subscript) * size`. It is used by Pascal/array code as
the building block for multi-dimensional subscripting. apsim does **not** deliver
the VAX subscript-range trap; instead it flags an out-of-bounds subscript in `C`
(`C = (sub < low || sub > high)`), leaving N/Z from the computed offset and
V = 0.

### 5.7 Subroutine call/return: `bsb*` / `jsb` / `rsb`

`bsbb` (`0x10`), `bsbw` (`0x30`), and `jsb` (`0x16`) all push the return address
(`R[PC]`, which already points past the instruction) and jump:

```c
R[SP] -= 4; w32(R[SP], R[PC]); R[PC] = ops[0].addr;
```

`rsb` (`0x05`) pops it back: `R[PC] = r32(R[SP]); R[SP] += 4`. None of these
touch the condition codes. These are the lightweight (no-frame) call/return; the
frame-building `calls`/`callg`/`ret` are section 7.

### 5.8 Branch-on-bit

The bit-branch instructions test (and sometimes modify) one bit of a field base
— sharing the `field_bit`/`field_setbit` machinery of section 3, so the base may
be a register or memory:

| mnemonic | opcode | modify | branches if original bit was |
|---|---|---|---|
| `bbs` | `0xe0` | — | set |
| `bbc` | `0xe1` | — | clear |
| `bbss` | `0xe2` | set to 1 | set |
| `bbcs` | `0xe3` | set to 1 | clear |
| `bbsc` | `0xe4` | clear to 0 | set |
| `bbcc` | `0xe5` | clear to 0 | clear |
| `bbssi` | `0xe6` | set to 1 (interlocked) | set |
| `bbcci` | `0xe7` | clear to 0 (interlocked) | clear |
| `blbs` | `0xe8` | — | (bit 0 of a longword) set |
| `blbc` | `0xe9` | — | (bit 0 of a longword) clear |

The test reads the **original** bit *before* any modify, then writes the new
value, then branches on the original. `bbssi`/`bbcci` are the interlocked forms
(spin-lock primitives); on this uniprocessor sim they behave exactly like
`bbss`/`bbcc`. `blbs`/`blbc` are the common "test the low bit of a longword"
special case (`ops[0].val & 1`) used for boolean flags. None set condition codes.

## 6. Faults, mode, and miscellaneous PSW instructions

### 6.1 `nop`, `halt`, `bpt`

`nop` (`0x01`) does nothing. `halt` (`0x00`) is privileged in user mode →
`raise_fault(4)` (SIGILL). `bpt` (`0x03`) is the breakpoint trap →
`raise_fault(5)` (SIGTRAP): with a guest handler (adb/sdb) it delivers, else it
stops. Because it is a *trap* (not a fault), `R[PC]` already points past the
`bpt`, so execution resumes after it.

### 6.2 `rei`

`rei` (`0x02`) is *legal* in user mode (NetBSD/vax libc uses it in
context-restore paths). apsim models the user-visible effect: pop a new PC and
PSL off the stack and take PC plus the four condition codes from the popped PSL
(`CC_C = psl&1`, `CC_V = (psl>>1)&1`, `CC_Z = (psl>>2)&1`, `CC_N = (psl>>3)&1`).

### 6.3 Privileged / system instructions

`ldpctx`/`svpctx` (`0x06`/`0x07`), `prober`/`probew` (`0x0c`/`0x0d`),
`mtpr`/`mfpr` (`0xda`/`0xdb`), `xfc` (`0xfc`), and the other change-mode
instructions `chme`/`chms`/`chmu` (`0xbd`/`0xbe`/`0xbf`) all fault in user mode
(`raise_fault(4)`). They never appear in a user program; they are recognized only
so the diagnostic names the instruction instead of saying "unimplemented
opcode". The `bugw`/`bugl` bugcheck opcodes (the `0xff` escape, mapped to
`0x2fe`/`0x2fd`) always take a reserved-instruction fault, as does the `0xfe`
escape byte itself.

### 6.4 `chmk` — the syscall trap

`chmk` (`0xbc`, `code`) is where the guest enters the "kernel". apsim records
`ChmkPC = opc_pc` (so a restartable syscall can back up to it) and calls
`do_syscall(ops[0].val, R[AP] + 4)`. The argument list is pointed to by the
argument pointer `AP`: `R[AP]` holds the argument count and the arguments begin
at `AP + 4`. The syscall machinery itself is [04](04-syscalls.md); note only that
signal delivery uses the same call convention as `do_call` — see
[05](05-signals.md).

### 6.5 `pushr` / `popr`

`pushr` (`0xbb`, `mask`) pushes the masked registers **high-numbered first**
(loop `k = 15..0`), so R0 ends at the lowest address; `popr` (`0xba`) pops them
back **low-numbered first** (`k = 0..15`). This ordering is the same one
`do_call` uses for its entry-mask register save (section 7), so a `pushr`
followed later by a matching `popr` restores correctly. Neither sets condition
codes.

### 6.6 `bispsw` / `bicpsw` / `movpsl`

apsim maintains no packed PSW during execution, so these synthesize one from the
four `CC_*` ints:

- `bispsw` (`0xb8`) ORs the low 4 bits of its operand into N/Z/V/C. The
  trap-enable bits (4..7) are accepted but not modeled. (libc's `wait3` uses
  `bispsw $0xf` as a marker.)
- `bicpsw` (`0xb9`) clears the corresponding CC bits.
- `movpsl` (`0xdc`) stores a longword PSL built as
  `(N<<3)|(Z<<2)|(V<<1)|C` — just the condition codes; the privileged upper
  half is not modeled.

### 6.7 The `default` case → FP or fault

The `switch` `default` first offers the opcode to `fp_dispatch(op, ops, type)`
(the scalar/vector floating-point core — [03](03-floating-point-vector.md)). If
that does not recognize it, `raise_fault(4)` (SIGILL) is attempted, and failing
a handler the interpreter `die()`s naming the opcode — so a real gap is never
silent.

After every instruction, if single-step tracing is armed (`TraceStep`, set by a
ptrace `PT_STEP`), the loop posts a pending SIGTRAP with `si_code = TRAP_TRACE`
so the tracer gets a trace-stop after exactly one instruction (see
[09](09-ptrace.md)).

## 7. Procedure-call frames (`apsim_call.c`)

`calls` and `callg` build a full VAX call frame; `ret` unwinds it. Both share
`do_call(dest, arglist, is_calls, argcount)`.

### 7.1 `calls` vs `callg`

- **`callg`** (`0xfa`, `arglist, dst`) — the argument list already exists in
  memory; `do_call(ops[1].addr, ops[0].addr, 0, 0)` is called with `is_calls =
  0` and `arglist` = the caller-supplied list address.
- **`calls`** (`0xfb`, `numarg, dst`) — the caller has already pushed the
  arguments; `calls` pushes the **argument count** as one more longword
  (`R[SP] -= 4; w32(R[SP], n)`), forming the list on the stack, and calls
  `do_call(dst, R[SP], 1, n)` with `is_calls = 1`. On return, `ret` will pop the
  count word *and* the arguments (see 7.4).

### 7.2 What `do_call` builds

The entry point `dest` begins with a 2-byte **register-save mask** (`mask =
r16(dest)`); bits 0..11 name registers R0..R11 to preserve. `do_call`:

1. Reads the mask and records the current SP's low two bits as **SPA**
   (stack-alignment) so `ret` can restore any pre-call misalignment, then aligns
   SP down to a longword boundary (`sp &= ~3u`).
2. Pushes the masked registers **R11 highest address down to R0 lowest** (loop
   `i = 11..0`), so a `ret` restoring R0..R11 from low to high matches.
3. Pushes saved `PC` (the return address), `FP`, and `AP`.
4. Pushes the **frame longword**:
   `SPA<31:30> | S<29> | mask<27:16> | savedPSW<15:0>`, where `S` (bit 29) is 1
   for `calls`, 0 for `callg`, and the 12-bit entry mask is remembered in bits
   16..27. (The saved-PSW field is written as 0 — apsim carries its PSW as the
   four `CC_*` ints, and the frame word's job here is to carry SPA/S/mask for the
   unwind.)
5. Pushes the **condition-handler longword** (0 — no handler established).
6. Sets `FP` to point at that condition-handler word, `AP` to `arglist`,
   `SP = FP`, clears the four condition codes, and enters at **`dest + 2`** —
   two bytes *past the register-save mask* that begins the callee.

```
   higher addresses
   ┌───────────────────────────────┐
   │ (caller's stack, args for      │
   │  calls: pushed by caller,      │
   │  then the arg-count longword)  │  <- AP points here (count @ AP, args @ AP+4)
   ├───────────────────────────────┤
   │ saved R11        (if in mask)  │   pushed R11..R0, highest addr first,
   │  ...                           │   so R0 is at the lowest of these
   │ saved R0         (if in mask)  │
   ├───────────────────────────────┤
   │ saved PC  (return address)     │
   ├───────────────────────────────┤
   │ saved FP                       │
   ├───────────────────────────────┤
   │ saved AP                       │
   ├───────────────────────────────┤
   │ frame longword                 │   SPA<31:30> | S<29> | mask<27:16> | PSW<15:0>
   ├───────────────────────────────┤
   │ condition-handler longword (0) │  <- FP, SP point here after the call
   └───────────────────────────────┘
   lower addresses  (stack grows down)
```

### 7.3 Why `argcount` is unused

`do_call`'s last parameter is explicitly `(void)argcount;`. The argument count
is not needed as a C variable because **it lives in guest memory via AP**: for
`calls` the count was just pushed as the first longword of the arg list, and `AP`
now points at it; `do_ret` reads it back off the stack when it needs to pop the
arguments. Keeping it out of a host variable means the guest's own memory is the
single source of truth for the frame — exactly as on real hardware.

### 7.4 `do_ret`

`ret` (`0x04`) reverses the build using `FP`:

1. Skip the condition-handler longword, read the **frame longword**, and recover
   `mask` (bits 16..27), `SPA` (bits 30..31), and `S` (bit 29).
2. Restore `AP`, `FP`, `PC` from the frame.
3. Restore the masked registers **R0..R11 low to high** (matching the push
   order).
4. Add `SPA` back to SP to **undo the longword alignment** `calls`/`callg` forced.
5. If `S` (this was a `calls`): read the argument-count longword (low byte) and
   pop `4 + 4*n` bytes — the count word plus its `n` argument longwords.
6. Commit `SP`.

`do_ret` restores no condition codes from the frame — the callee's CC at the
`ret` are the caller's post-call CC, per the VAX calling standard.

## 8. Packed decimal and `editpc` (`apsim_call.c`)

The BSD `printf` family formats numbers through the packed-decimal and `editpc`
instructions, so apsim implements enough of them to reproduce libc output.

### 8.1 The packed-decimal byte format

A packed-decimal string of `len` digits occupies `len/2 + 1` bytes: **two digits
per byte, most-significant digit first**, and the **sign in the low nibble of the
last byte**. When `len` is even a leading zero pads the first byte's high nibble.
`packed_digit(addr, len, i)` returns digit `i` (0 = most significant);
`packed_sign_neg(addr, len)` reads the sign nibble at `addr + len/2`;
`packed_to_i64(addr, len)` reads the whole string as a signed 64-bit integer
(values wider than ~18 digits overflow — the same practical limit the code notes
for `cvtlp`).

Sign nibble conventions:

| nibble | meaning |
|---|---|
| `0xA` | positive |
| `0xB` | **negative** |
| `0xC` | positive (preferred; what `cvtlp` writes) |
| `0xD` | **negative** (preferred; what `cvtlp` writes) |
| `0xE` | positive |
| `0xF` | positive (unsigned) |

`packed_sign_neg` returns true for **only `0xB` and `0xD`**; every other nibble
is treated as positive.

### 8.2 `cvtlp` and the packed-arithmetic family

`cvtlp(val, len, dst)` (`cvtlp` = `0xf9`, `src, len, dst`) converts a signed
integer to a `len`-digit packed string: it zeroes the bytes, writes the sign
nibble (`0xD` if negative else `0xC`), then peels decimal digits least
significant first. Condition codes: `N = neg && val != 0`, `Z = (val == 0)`,
`V = (a != 0)` — i.e. **V flags digits lost** because `val` had more digits than
`len` — and `C = 0`. The `val` argument is `int64_t` so the intermediate
17-digit values the float path builds (e.g. `1.5e16`) do not overflow; the real
`cvtlp` still passes a 32-bit longword, which promotes cleanly.

The remaining packed operations are implemented on top of `packed_to_i64` +
`cvtlp` — that is, they convert to a host `int64_t`, do the arithmetic natively,
and convert back:

| mnemonic | opcode | operation |
|---|---|---|
| `movp` | `0x34` | copy packed string; N/Z/V from the source |
| `cvtpl` | `0x36` | packed → longword |
| `cvtps` | `0x08` | packed → leading-separate numeric |
| `cvtsp` | `0x09` | leading-separate → packed |
| `cvtpt` | `0x24` | packed → trailing-overpunch (via table) |
| `cvttp` | `0x26` | trailing-overpunch → packed (via table) |
| `addp4` | `0x20` | `dst += src1` |
| `addp6` | `0x21` | `dst = src1 + src2` |
| `subp4` | `0x22` | `dst −= src1` |
| `subp6` | `0x23` | `dst = src2 − src1` |
| `mulp` | `0x25` | `dst = src1 * src2` |
| `divp` | `0x27` | `dst = src2 / src1` (`src1 == 0` → `raise_fault(8)`) |
| `cmpp3` | `0x35` | compare, equal lengths |
| `cmpp4` | `0x37` | compare, independent lengths |
| `ashp` | `0xf8` | arithmetic shift (decimal scale), with round-half-up |

**Known simplification:** this is *not* true BCD arithmetic — it is decimal
values marshalled through a 64-bit host integer. It is exact for the value ranges
libc's `printf` produces (well within 18 digits) but would lose precision on
genuinely huge packed operands, and it does not raise the VAX decimal-overflow
trap (`cvtlp` flags digit loss in V instead). `divp` guards division by zero via
`raise_fault(8)` exactly like the integer divides.

### 8.3 `editpc` — the edit-pattern interpreter

`editpc` (`0x38`, `len, src, pattern, dst`) formats a packed source under control
of a byte-coded **edit pattern**, producing the destination character string.
`editpc(len, src, patt, dst)` first scans the source to learn its sign
(`packed_sign_neg`) and whether it is all-zero, then walks the pattern byte by
byte. State it carries: `signif` (have we emitted a significant digit yet),
`fill` (the fill/pad char, initially space `0x20`), `plus`/`minus` (the sign
characters, initially space and `'-'`), `signch` (the currently selected sign
char), and `srci` (the next source digit index).

Pattern opcodes handled:

| opcode | name | effect |
|---|---|---|
| `0x00` | `EO$END` | end of pattern (stop) |
| `0x01` | `END_FLOAT` | if not yet significant, emit `signch` and set significance |
| `0x02` | `CLEAR_SIGNIF` | `signif = 0` |
| `0x03` | `SET_SIGNIF` | `signif = 1` |
| `0x04` | `STORE_SIGN` | emit `signch` |
| `0x40` | `LOAD_FILL` | `fill` = next pattern byte |
| `0x41` | `LOAD_SIGN` | `signch` = next byte |
| `0x42` | `LOAD_PLUS` | set `plus` = next byte; if source non-negative, `signch = plus` |
| `0x43` | `LOAD_MINUS` | set `minus` = next byte; if source negative, `signch = minus` |
| `0x44` | `INSERT` | emit next byte if significant, else `fill` |
| `0x45` | `BLANK_ZERO` | (approximated — consumes its byte, does nothing) |
| `0x8n` | `FILL` | emit `fill` n times |
| `0x9n` | `MOVE` | move n source digits: a nonzero digit sets significance; emit `'0'+digit` if significant else `fill` |
| `0xAn` | `FLOAT` | move n digits, floating `signch` in front of the first significant digit |

Any unrecognized opcode stops the interpreter defensively (so `EO$REPLACE_SIGN`
`0x46` and `EO$ADJUST_INPUT` `0x47`, which apsim does not implement, terminate
cleanly rather than corrupting output).

On completion `editpc` sets the registers and codes:

| register | value |
|---|---|
| R0 | 0 |
| R1 | `src` (start of the source) |
| R2 | 0 |
| R3 | `patt` (one past `EO$END`) |
| R4 | 0 |
| R5 | `dp` (one past the last char written) |

`CC_N = neg && !zero`, `CC_Z = zero`, `CC_V = 0`, `CC_C = signif`.

**Honesty about the deviation.** apsim's `editpc` is a **simplified model** of
the real VAX `EDITPC`, adequate for BSD `printf`'s `%d`/`%e`/`%f` patterns but
not bit-exact against hardware:

- `BLANK_ZERO` is **approximated to a no-op** — it consumes its length byte but
  does not go back and blank the destination when the result turns out to be
  zero, so a zero value is not re-blanked the way real hardware would.
- The **default plus character is a space** (`0x20`) and the default fill is a
  space; a strict `EDITPC` derives the emitted sign from the pattern with no such
  built-in default.
- The completion registers R1/R3/R5 point at start-of-source / end-of-pattern /
  end-of-destination but are **not** advanced/measured exactly as the
  architecture specifies for R1 (source end) in all cases.
- There is no reserved-operand fault, no decimal-overflow detection, and the
  unimplemented pattern opcodes (`0x46`/`0x47`) stop rather than execute.

These are called out so a maintainer chasing a formatting mismatch does not have
to rediscover them from the source.

---

## Cross-references

- [01 — The guest machine](01-guest-machine.md): memory accessors (`rb`/`wb`/
  `r16`/`r32`/`w32`), the register file, `decode_opnd`/`store_opnd`, and the
  fetch/decode loop that feeds every `case` here.
- [03 — Floating point and the vector unit](03-floating-point-vector.md): the
  `default`-case `fp_dispatch` path and the softfloat.
- [05 — Signals](05-signals.md): `raise_fault` delivery and the shared CPU call
  convention (`do_call`) used to deliver a signal between instructions.
