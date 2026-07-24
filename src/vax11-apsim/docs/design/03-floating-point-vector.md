# 03 — Floating point and the vector unit

This chapter documents the bit-exact software floating point that implements the
four VAX formats (F, D, G, H) and the vector processor. Both live in
`apsim_core.c`; the arithmetic core is a shared header, `../common/vaxfp.h`,
used by all three tools (as/das/apsim). It assumes you have read
[00 — Overview](00-overview.md) and [01 — The guest machine](01-guest-machine.md),
in particular the operand-decode model (`decode_opnd`, `struct opnd`) and the
`0xFD` (ESCD) escape that forms `op = 0x100 | byte`.

Source anchors are given as `file:function`. Line numbers drift; the function
and struct names are stable. The two files that matter here:

- `common/vaxfp.h` — the softfloat: `Vfp`/`Hfp` types, unpack/pack/round, and
  add/sub/mul/div/cmp plus the integer and cross-format converters.
- `apsim_core.c` — the dispatchers `fp_dispatch` (F/D), `fp_dispatch_gh` (G/H),
  and `vec_dispatch` (vector), plus the thin `struct opnd` glue
  (`vfp_op`/`vfp_store`, `vec_unpack`/`vec_pack`/`vec_fbits`).

Accuracy of the bit layouts is the whole point of this subsystem; every layout
below is transcribed from the shifts and masks in the code, not paraphrased.

---

## 1. Why software floating point

**No host `float` or `double` is used anywhere in the instruction emulation.**
Every floating operation is carried out in integer arithmetic that reproduces
the VAX hardware result bit-for-bit, on every host, independent of the host's
own float format and independent of the host FPU rounding mode. This is stated
at the top of `vaxfp.h`:

> Host-independent integer softfloat: every operation reproduces the VAX
> hardware result bit-for-bit, regardless of the host's own float format.

The reason is recorded in the header comment and in
`apsim_core.c` (just above `vfp_op`): apsim originally converted VAX floats
through the host `double`, but IEEE-754 `double` has a 52-bit fraction while VAX
`D_floating` has a 55-bit fraction — **three mantissa bits short** — so the host
path did *not* reproduce genuine VAX results. Concretely, the cross assembler's
`--std=3bsd` mode must reproduce 3BSD's `atof`, which is literally a chain of
`muld2`/`addd2`/`divd2` (`libc/gen/atofo.s`), and apsim must be able to rebuild
the genuine tape `libnm.a` objects byte-for-byte. Neither is possible unless
D arithmetic is exact to all 56 significand bits. The softfloat delivers that;
the host-double path could not, and was removed.

Where it is enforced: the enforcement is structural, not a runtime check. The
only floating types in play are `Vfp`, `Hfp`, `uint32_t`/`uint64_t` and
`__uint128_t`. Grepping `vaxfp.h` for `float`/`double` finds exactly one
occurrence of `double` — the two flags `za`/`zb` in `vfp_cmp` — and they are
used purely as 0/1 booleans (`za = (a.cls==VFP_ZERO)`), never in any arithmetic
that produces a value. So no rounding or precision of the host FPU can ever
reach a guest-visible result. `apsim_core.c` likewise contains no `float`/
`double` on any FP path; all FP flows through `vaxfp.h`.

apsim also does **not** model the VAX floating exceptions. A real VAX faults on
reserved-operand, overflow, underflow, and divide-by-zero; apsim instead
propagates a reserved-operand *class* through the arithmetic and emits sentinel
bit patterns on overflow/underflow (see §4). The condition codes are still set.

---

## 2. The four VAX formats

The VAX has four floating formats. All share the same shape — sign, biased
exponent, hidden-bit fraction — and all are stored in the PDP-11
"word-swapped" (a.k.a. "PDP-endian") byte order, in which the number is a
sequence of 16-bit words with the sign/exponent in the *first* (lowest-address)
word.

| format | width | sign | exp bits | stored frac bits | exp bias | precision (incl. hidden) | internal type |
|---|---:|---:|---:|---:|---:|---:|---|
| F | 4 bytes (32b) | 1 | 8 | 23 | 128 | 24 | `Vfp` |
| D | 8 bytes (64b) | 1 | 8 | 55 | 128 | 56 | `Vfp` |
| G | 8 bytes (64b) | 1 | 11 | 52 | 1024 | 53 | `Vfp` |
| H | 16 bytes (128b) | 1 | 15 | 112 | 16384 | 113 | `Hfp` |

The `fbits` constants (`vaxfp.h`) name the *stored* fraction width:

```c
#define VAXFP_FBITS_F 23
#define VAXFP_FBITS_D 55
#define VAXFP_FBITS_G 52
#define VAXFP_FBITS_H 111   /* vestigial: hfp_round hardcodes bit15 (=112 frac) */
```

Note `VAXFP_FBITS_H` is defined but unused; H rounding is hardcoded (§4).
Treat the 112-bit figure from the H struct/round code as authoritative, not the
`111` here.

### 2.1 The hidden bit and the "-1"

The single subtlety that dominated the early bugs: **the VAX hidden bit has
weight 1/2, not 1.** The normalized fraction lies in `[0.5, 1)`, and the leading
1 sits at the *half* place. So the architectural definition of a stored
`(sign, exp, frac)` is

```
value = (-1)^sign * (0.1F) * 2^(exp - bias)          with 0.1F in [0.5, 1)
```

Rewritten with the mantissa normalized to `[1, 2)` — the form the code's
comments use — the exponent picks up an extra `-1`:

```
value = (-1)^sign * (1 + frac/2^fbits) * 2^(exp - bias - 1)
```

For F/D that is `2^(exp - 129)`, for G `2^(exp - 1025)`, for H `2^(exp - 16385)`.
The `apsim_core.c` comment above `vfp_op` states it directly, together with the
consequence of getting it wrong:

> `(1 + frac/2^fbits) * 2^(exp-129)` … the -129, not -128, is the /2 for the
> hidden bit being the half place; getting this wrong made every constant read
> 2x too large.

Everywhere below, `bias` is the architectural excess value (128/128/1024/16384)
and the effective mantissa-in-`[1,2)` exponent is `exp - bias - 1`.

### 2.2 Word-swapped memory layout

Each format is loaded as one or more little-endian longwords (`o->val`,
`o->val2`, `o->val3`, `o->val4` from `decode_opnd`), then the unpack helpers
pick the fields apart. The bit positions below are exactly the shifts in
`vfp_unpack_f/_d/_g` and `hfp_unpack`.

**F (`vfp_unpack_f`, one longword `f`):**

```
f bit  31 ................ 16 15 14 ........ 7 6 .... 0
        [ fraction<15:0>     ] S  [ exp<7:0>  ] [frac<22:16>]
```

- `S = (f>>15)&1`, `e = (f>>7)&0xff`.
- `frac = ((f & 0x7f) << 16) | (f >> 16)` — the high 7 fraction bits come from
  `f<6:0>` and the low 16 from `f<31:16>`. In *address* order the first 16-bit
  word (bytes 0–1) holds sign+exp+frac<22:16>; the second word (bytes 2–3) holds
  frac<15:0>.

**D (`vfp_unpack_d`, longwords `lo`, `hi`):** same first-word layout as F, and
the 55-bit fraction is assembled most-significant-word-first across four 16-bit
words:

```
frac = ((lo & 0x7f) << 48)      /* frac<54:48>, from lo<6:0>  */
     | ((lo >> 16)  << 32)      /* frac<47:32>, from lo<31:16> */
     | ((hi & 0xffff) << 16)    /* frac<31:16>, from hi<15:0>  */
     |  (hi >> 16);             /* frac<15:0>,  from hi<31:16> */
```

**G (`vfp_unpack_g`, longwords `lo`, `hi`):** 11-bit exponent, 52-bit fraction:

```
S = (lo>>15)&1;   e = (lo>>4)&0x7ff;      /* exp at lo<14:4> */
frac = ((lo & 0xf) << 48)    /* frac<51:48>, from lo<3:0> */
     | ((lo >> 16) << 32)    /* frac<47:32> */
     | ((hi & 0xffff) << 16) /* frac<31:16> */
     |  (hi >> 16);          /* frac<15:0>  */
```

**H (`hfp_unpack`, longwords `v0..v3`):** the first 16-bit word holds sign+exp
only — **no fraction** — and the 112-bit fraction spans seven 16-bit words,
most-significant first, starting in the second word. From `vaxfp.h`:

> Words are PDP-endian: v0..v3 are the four little-endian longwords; within v0,
> word0 = sign(bit15)+exp(bits14-0), no fraction; frac starts at word1.

```
S = (v0>>15)&1;  e = v0 & 0x7fff;               /* 15-bit exp, no hidden frac in word0 */
w1=v0>>16; w2=v1&0xffff; w3=v1>>16; w4=v2&0xffff; w5=v2>>16; w6=v3&0xffff; w7=v3>>16;
frac = w1<<96 | w2<<80 | w3<<64 | w4<<48 | w5<<32 | w6<<16 | w7;   /* frac<111:0> */
```

### 2.3 Zero and reserved operand

For every format the exponent field being 0 is special, and the sign selects
which special value it is (`vaxfp.h`, header comment and each unpack):

```
exp==0, sign==0  ->  +0.0            (the only VAX zero: there is no -0)
exp==0, sign==1  ->  reserved operand (on a real VAX, a fault)
```

---

## 3. Internal representations

Unpacking converts the memory bits into a normalized *internal* form on which
all the arithmetic runs, then packing re-rounds and re-encodes. There are two
internal types: `Vfp` (64-bit significand) for F/D/G, and `Hfp` (128-bit
significand) for H.

```c
#define VFP_ZERO 0
#define VFP_NORM 1
#define VFP_ROP  2                 /* reserved operand */

typedef struct { int cls; int sign; int exp; uint64_t     sig; } Vfp;   /* F/D/G */
typedef struct { int cls; int sign; int exp; __uint128_t  sig; } Hfp;   /* H     */
```

Meaning of the fields (identical intent in both types, differing only in `sig`
width):

- `cls` — the class: `VFP_NORM`, `VFP_ZERO`, or `VFP_ROP`. The same enum serves
  both types. For zero and reserved operand, `sig` and `exp` are 0.
- `sign` — 0/1.
- `sig` — the significand, **normalized so the top bit is set**: bit 63 for
  `Vfp`, bit 127 for `Hfp`. So `Vfp.sig` lies in `[2^63, 2^64)` and `Hfp.sig` in
  `[2^127, 2^128)`. The hidden 1 is thus *explicit* internally, at the very top.
- `exp` — a binary exponent such that the represented value is

  ```
  value = (-1)^sign * sig * 2^exp
  ```

  with `sig` at that top-bit normalization. Because `sig` carries the hidden 1
  at bit 63/127 rather than at the units place, `exp` is offset from the
  architectural exponent by the significand width. From `vfp_unpack_f`:

  ```c
  x.sig = ((uint64_t)1<<63) | ((uint64_t)frac<<40);
  x.exp = e - 192;   /* (1.frac)*2^(e-129) = sig*2^(e-129-63); 129+63 = 192 */
  ```

  i.e. `exp = (e - bias - 1) - 63`. The same holds for D (`e-192`), for G
  `x.exp = e - 1088` (`(e-1025) - 63`), and for H `x.exp = e - 16512`
  (`(e-16385) - 127`). The `frac<<N` shift in each unpack places the stored
  fraction immediately below the hidden bit: `<<40` for F (23 bits under bit 63),
  `<<8` for D (55 bits), `<<11` for G (52 bits), `<<15` for H (112 bits under
  bit 127).

F, D and G all unpack to the *same* `Vfp` shape (same bias-129 normalization);
they differ only in how many fraction bits survive rounding (23 vs 55 vs 52) and
in the exponent width. The header states this explicitly:

> F and D unpack to the same shape (both bias 129 relative to this
> normalization); they differ only in how many fraction bits survive rounding.

**Zero** is produced by `vfp_zero()` / `hfp_zero()` — `cls=VFP_ZERO`, `sign=0`,
everything else 0 — and there is only the one (positive) zero. **Reserved
operand** is produced by giving a result `cls=VFP_ROP`; every arithmetic op
that sees a `VFP_ROP` input returns a `VFP_ROP` result (§5), so a reserved
operand propagates rather than faulting. On pack, a `VFP_ROP` becomes the
canonical reserved-operand bit pattern (§4).

`H <-> F/D/G` conversion is a pure significand-width move plus an exponent
shift of 64 (the width difference between bit 127 and bit 63), with the caller
re-rounding to the target precision:

```c
static Vfp hfp_to_vfp(Hfp h){ Vfp x; x.cls=h.cls; x.sign=h.sign; x.exp=h.exp+64; x.sig=(uint64_t)(h.sig>>64);      return x; }
static Hfp vfp_to_hfp(Vfp v){ Hfp x; x.cls=v.cls; x.sign=v.sign; x.exp=v.exp-64; x.sig=(__uint128_t)v.sig<<64;     return x; }
```

---

## 4. unpack / pack / round

### 4.1 Rounding: VAX round-half-away

VAX rounding is round-to-nearest, ties away from zero (on the magnitude). The
header states why no sticky bit is needed:

> Rounding: VAX rounds by adding a 1 at the bit just below the retained LSB and
> truncating -> round-to-nearest, ties away from zero. Only the guard bit
> matters (the discarded tail never changes the direction), so no sticky bit is
> tracked.

The 64-bit rounder (`vfp_round_sig`) works on a `Vfp.sig` normalized with the
hidden 1 at bit 63, keeping `fbits` fraction bits below it:

```c
static void vfp_round_sig(uint64_t *sigp, int *expp, int fbits)
{
    int drop = 63 - fbits;                 /* discarded low bits: F=40, D=8, G=11 */
    uint64_t sig = *sigp;
    if (drop > 0) {
        uint64_t guard = (uint64_t)1 << (drop-1);   /* the bit just below the LSB kept */
        uint64_t r = sig + guard;                   /* add guard = round half away */
        if (r < sig) {                              /* carry rippled out of bit63 */
            r = ((uint64_t)1<<63) | (r>>1);         /* renormalize: sig=2^63, ... */
            *expp += 1;                             /* ... exp++ */
        }
        r &= ~(((uint64_t)1<<drop)-1);              /* truncate the dropped bits */
        *sigp = r;
    }
}
```

The retained field is bits `[63 : 63-fbits]`; the guard is the next bit down.
Adding the guard and truncating *is* the whole rule. The one interesting case is
the rounding carry overflowing bit 63 (e.g. all-ones significand): the code
shifts `sig` right one, forces bit 63 back on, and bumps `exp` — the "renormalize
on carry" case.

The 128-bit rounder (`hfp_round`) is the same idea, hardcoded to keep 112
fraction bits (guard at bit 14, LSB kept at bit 15):

```c
static void hfp_round(__uint128_t *sigp, int *expp)
{
    __uint128_t sig=*sigp, guard=(__uint128_t)1<<14, r=sig+guard;  /* bit below LSB(bit15) */
    if (r < sig){ r=((__uint128_t)1<<127)|(r>>1); *expp+=1; }      /* carry -> renormalize */
    r &= ~(((__uint128_t)1<<15)-1);                                /* truncate */
    *sigp = r;
}
```

### 4.2 Pack: internal → memory, with rounding

Each format has a packer: `vfp_pack_f` (returns a 32-bit longword),
`vfp_pack_d` / `vfp_pack_g` (write `lo`/`hi`), and `hfp_pack` (writes
`v0..v3`). Structure of `vfp_pack_f`, representative of all four:

```c
static uint32_t vfp_pack_f(Vfp x)
{
    if (x.cls==VFP_ZERO) return x.sign ? 0x00008000u : 0;   /* +0; a "-0" -> ROP pattern */
    if (x.cls==VFP_ROP)  return 0x00008000u;                /* reserved operand */
    sig=x.sig; exp=x.exp;
    vfp_round_sig(&sig,&exp,VAXFP_FBITS_F);                 /* round to 23 frac bits */
    e = exp + 192;                                          /* back to the stored field */
    if (e>255) return x.sign ? 0xffff8000u : 0xffff7f00u;   /* overflow: saturate */
    if (e<1)   return x.sign ? 0x00008000u : 0;             /* underflow -> 0 */
    /* reassemble the word-swapped bits from (sig>>40) */
    ...
}
```

Points a maintainer must know:

- **Rounding happens in the packer**, at the target precision. `sig` is rounded
  to `fbits` and `exp` is adjusted (`exp+192` for F/D, `exp+1088` for G,
  `exp+16512` for H — the inverse of the unpack offsets).
- **Reserved operand** packs to the canonical pattern: F `0x00008000`, D/G
  `lo=0x8000, hi=0`, H `v0=0x8000, v1=v2=v3=0` — i.e. sign bit set, exp field 0,
  which is exactly the `exp==0, sign==1` reserved encoding from §2.3.
- **Zero** packs to all-zero for `+0`; note `vfp_pack_f` maps a *negative* zero
  (which should not occur, since `vfp_zero()` sets `sign=0`) to `0x8000`, the
  ROP pattern — a defensive corner, flagged by the header's own "keep sign? VAX
  +0 only" comment.
- **Overflow / underflow do not fault** (apsim models no FP exceptions). They
  return sentinel patterns:

  | format | positive overflow | negative overflow | underflow (pos) | underflow (neg) |
  |---|---|---|---|---|
  | F | `0xffff7f00` | `0xffff8000` | `0` | `0x00008000` |
  | D | `lo=0xffff7f00,hi=~0` | `lo=0xffff8000,hi=~0` | `0` | `lo=0x8000` |
  | G | `lo=0xfff0,hi=~0` | `lo=0xffff8000,hi=~0` | `0` | `lo=0x8000` |
  | H | `v0=0xfff8,rest ~0` | `v0=0xffff8000,rest ~0` | `0` | `v0=0x8000` |

  The positive-overflow constants saturate toward a very large magnitude. Be
  aware of an asymmetry: the *negative* overflow/underflow low word `…8000`
  has sign=1 with an exponent field that reads back as 0, i.e. it decodes as a
  **reserved operand**, not a large negative number. This is a deliberately
  approximate saturation, not an attempt to reproduce a real VAX overflow fault.

### 4.3 Constructors and integer conversion

- `vfp_zero` / `hfp_zero` — the canonical `+0`.
- `vfp_from_u64_scaled(mag, scale, sign)` — normalizes a nonzero magnitude so
  bit 63 is set (counting the left shift `sh`), giving `sig=mag`,
  `exp = scale - sh`. `vfp_from_long` / `hfp_from_long` build a float from a
  signed 32-bit integer this way (used by `cvtbf`/`cvtwf`/`cvtlf`, etc.). For
  `cvtlf` this can round when the integer needs more than 23 significant bits.
- `vfp_neg` / `hfp_neg` — flip `sign` unless the value is zero.
- `vfp_to_long(v, roundf)` / `hfp_to_long(v, roundf)` — convert to a 32-bit
  integer: `sh = -v.exp` gives the right shift; `roundf=0` truncates toward
  zero (`cvtfl`/`cvtdl`/`cvtgl`/`cvthl`), `roundf=1` adds the guard bit first
  (`cvtrfl`/`cvtrdl`/`cvtrgl`/`cvtrhl`). Overflow saturates to
  `0x7fffffff`/`0x80000000`.
- `vfp_round_to(x, fbits)` — re-round an already-unpacked value to a different
  precision, the engine behind `cvtfd`/`cvtdf`/`cvtgf`/`cvthf`/`cvthd`/`cvthg`.

---

## 5. Arithmetic

All arithmetic operates on the top-bit-normalized internal form. Every op takes
the `VFP_ROP`/`VFP_ZERO` classes first, then does the numeric work on
`VFP_NORM`. The code is dense by design — each routine is a few lines of
128-bit integer manipulation — so the invariants below are the documentation.

### 5.1 Reserved-operand and zero handling (all ops)

Uniform across `vfp_add/sub/mul/div` and the `hfp_` equivalents:

- Any `VFP_ROP` input → `VFP_ROP` result. In `vfp_div`/`hfp_div`, a **zero
  divisor** also yields `VFP_ROP` (there is no infinity in this softfloat).
- `mul`: a zero operand → `+0`. `div`: a zero dividend (nonzero divisor) → `+0`.
- `add`/`sub`: a zero operand returns the other operand unchanged.

### 5.2 Multiply (`vfp_mul`, `hfp_mul`)

`vfp_mul` forms the full 128-bit product of the two 64-bit significands with a
`__uint128_t`, then renormalizes the top bit back to bit 63:

```c
p = (__uint128_t)a.sig * (__uint128_t)b.sig;   /* in [2^126, 2^128) */
exp = a.exp + b.exp;
if (p>>127) { sig = (uint64_t)(p>>64); exp += 64; }   /* MSB at bit127 */
else        { sig = (uint64_t)(p>>63); exp += 63; }   /* MSB at bit126 */
vfp_round_sig(&sig,&exp,fbits);
```

`hfp_mul` needs a 256-bit product; it does it by four 64×64 partials
(`ll, lh, hl, hh`), combines the top 128 bits into `phi`, and normalizes the
same way (MSB at bit 255 → `exp+=128`, else at bit 254 → `phi<<1` bringing in
one bit of `mid`, `exp+=127`).

### 5.3 Divide (`vfp_div`, `hfp_div`)

`vfp_div` shifts the dividend significand up by 64 and divides by the divisor
significand, giving a quotient in `(2^63, 2^65)` that it renormalizes to bit 63:

```c
num = (__uint128_t)a.sig << 64;
q   = num / (__uint128_t)b.sig;      /* in (2^63, 2^65) */
exp = a.exp - b.exp - 64;
if (q>>64) { sig=(uint64_t)(q>>1); exp+=1; } else sig=(uint64_t)q;
vfp_round_sig(&sig,&exp,fbits);
```

`hfp_div` cannot use a single hardware divide (no 256/128 primitive), so it does
**bit-by-bit long division**: 128 iterations of compare-subtract-shift producing
a 128-bit quotient `q ~= (a.sig/b.sig)*2^127`, tracking a `carry` bit for the
remainder's overflow past bit 127, then normalizing (`exp -= 127`, plus a
one-bit fixup if the quotient's top bit is clear) and rounding.

### 5.4 Add / subtract (`vfp_add`, `hfp_add`)

`vfp_sub(a,b) = vfp_add(a, vfp_neg(b))`. `vfp_add` aligns the two significands
in a 128-bit window and normalizes the sum back to bit 63. The header spells out
the alignment:

> Align in a 128-bit window: the larger operand's sig sits at bits[127:64]
> (<<64), the smaller is shifted down by the exponent difference so its bits land
> in the correct relative position (anything past bit 0 falls off — it is below
> the result's guard, which VAX ignores).

Mechanically (`vfp_add`): swap so `a` has the larger exponent; place
`A = a.sig<<63` (leaving bit 127 as add-carry room), `B = (b.sig<<63)>>diff`;
add or subtract by sign; if the result is 0 return `+0`; otherwise find the MSB
position `M`, shift it to bit 63, set `exp = a.exp + M - 126`, and round. Because
anything shifted past bit 0 is discarded, and VAX ignores everything below the
guard, no sticky bit is needed here either. `hfp_add` is the same construction
with a 128-bit significand (align at bit 126, normalize MSB to bit 127).

### 5.5 Compare (`vfp_cmp`, `hfp_cmp`)

Returns `-1 / 0 / +1` for `a<b / a==b / a>b` (VAX `cmpf`/`cmpd`/`cmpg`/`cmph`):
zeros compare equal to each other; a zero compares against a signed nonzero by
that operand's sign; unequal signs decide immediately; otherwise compare `exp`
then `sig`, negating the result when both are negative. (`vfp_cmp` declares its
two zero flags as `double`, but as noted in §1 they are used only as booleans.)

---

## 6. Scalar FP dispatch

The scalar side is two dispatchers in `apsim_core.c`, both reached from
`fp_dispatch` and both operating on the decoded `struct opnd ops[]` array.

### 6.1 Entry and routing (`fp_dispatch`)

`exec()` calls `fp_dispatch(op, ops, type)` from its `default:` case (any opcode
the main integer switch did not handle). `fp_dispatch`:

- **Base opcodes** (`op < 0x100`): F/D scalar ops, roughly `0x40`–`0x76`. Handled
  inline (see §6.3).
- **Escaped opcodes** (`op & 0x100`, from the `0xFD` ESCD prefix): these carry
  *both* the G/H scalar ops and the vector ops. `fp_dispatch` splits them by the
  low byte `b`:

  ```c
  if (b == 0x31 || (b>=0x34 && b<=0x37) || (b>=0x80 && b<=0x8f) ||
      (b>=0x9c && b<=0x9f) || (b>=0xa0 && b<=0xaf) || (b>=0xc0 && b<=0xef))
      return vec_dispatch(op, ops);      /* vector */
  return fp_dispatch_gh(op, ops);        /* G/H scalar */
  ```

  The two ranges are disjoint: G/H scalar uses bytes `0x32,0x33,0x40`–`0x7f`,
  `0x98,0x99,0xf6,0xf7`, none of which fall in the vector byte set above.

### 6.2 Operand flow through `struct opnd`

FP instructions receive their operands already decoded (see [01](01-guest-machine.md)):
each `struct opnd` carries `val` (low 32 bits), `val2` (next 32, for D/G/Q),
and `val3`/`val4` (upper 64, for H/octaword). The thin adapters pull the raw
VAX bits out of those fields and hand them to `vaxfp.h`:

```c
static Vfp vfp_op   (struct opnd *o, int isd) { return isd ? vfp_unpack_d(o->val,o->val2) : vfp_unpack_f(o->val); }
static Vfp vfp_op_g (struct opnd *o)          { return vfp_unpack_g(o->val, o->val2); }
static Hfp hfp_op   (struct opnd *o)          { return hfp_unpack(o->val,o->val2,o->val3,o->val4); }
```

Results are stored back and the condition codes set by matching adapters
(`vfp_store`, `vfp_store_g`, `hfp_store`), which pack the internal value and
write it through the generic `store_opnd`/`store_opnd_q`/`store_opnd_o` (register
or memory, 4/8/16 bytes). Every FP store also sets the condition codes via
`vfp_setcc`/`hfp_setcc`:

```
CC_N = (cls==VFP_NORM && sign);   CC_Z = (cls==VFP_ZERO);   CC_V = 0;   CC_C = 0;
```

Compares set `CC_N`/`CC_Z` from the three-way result and clear `CC_V`/`CC_C`;
the integer-target converts (`cvtfl`, etc.) use `setNZ` on the integer result.

The operand *ordering* conventions follow the integer ones (see
[02](02-instruction-set.md)): a 2-operand op computes `dst OP= src`
(`dst=ops[1]`, `src=ops[0]`); a 3-operand op computes `dst = src2 OP src1`
(`src1=ops[0]`, `src2=ops[1]`, `dst=ops[2]`), and the non-commutative `sub`/`div`
follow the `subl3`/`divl3` convention (`ops[1] OP ops[0]`).

### 6.3 F/D operations (`fp_dispatch`, base opcodes)

`isd = (op & 0x20) != 0` selects D vs F (the `0x60` block mirrors the `0x40`
block), and `fb = isd ? VAXFP_FBITS_D : VAXFP_FBITS_F` selects the rounding
precision. The op families:

| opcodes (F / D) | operation |
|---|---|
| `0x40/0x60`, `0x41/0x61` | `addf2/addd2`, `addf3/addd3` |
| `0x42/0x62`, `0x43/0x63` | `subf2/subd2`, `subf3/subd3` |
| `0x44/0x64`, `0x45/0x65` | `mulf2/muld2`, `mulf3/muld3` |
| `0x46/0x66`, `0x47/0x67` | `divf2/divd2`, `divf3/divd3` |
| `0x50/0x70`, `0x52/0x72` | `movf/movd`, `mnegf/mnegd` |
| `0x51/0x71`, `0x53/0x73` | `cmpf/cmpd`, `tstf/tstd` |
| `0x56`, `0x76` | `cvtfd` (F→D, exact widen), `cvtdf` (D→F, rounds) |
| `0x4c/0x4d/0x4e`, `0x6c/0x6d/0x6e` | `cvtbf/cvtwf/cvtlf`, `cvtbd/cvtwd/cvtld` (int→float) |
| `0x48/0x49/0x4a/0x4b`, `0x68/0x69/0x6a/0x6b` | `cvtfb/cvtfw/cvtfl/cvtrfl`, `cvtdb/cvtdw/cvtdl/cvtrdl` (float→int; the `r` forms round) |
| `0x4f/0x6f` | `acbf/acbd` — add then compare-and-branch |
| `0x54/0x74` | `emodf/emodd` — extended multiply, split integer/fraction |
| `0x55/0x75` | `polyf/polyd` — Horner polynomial evaluation |

`acbf/acbd` add `ops[1]` into the index `ops[2]`, store it back, then branch to
`ops[3].addr` if the index has met the limit `ops[0]` — using
`vfp_cmp(idx,lim) >= 0` when the addend is negative, `<= 0` when positive.

`emodf/emodd` multiply `mulr=ops[0]` by `muld=ops[2]` (the `mulrx` extension
byte `ops[1]` is ignored), split the product into an integer part (`vfp_to_long`,
truncating) stored at `ops[3]` and a fractional remainder stored at `ops[4]`.

`polyf/polyd` evaluate `sum c[k]*x^k` by Horner over a coefficient table at
`ops[2].addr` (`degree=ops[1].val & 0xffff`, coefficients stepping 4 bytes for F
or 8 for D), accumulating with `vfp_mul`+`vfp_add` and leaving the result in
`R0(:R1)`, with `R2=0`, `R3=table`.

### 6.4 G/H operations (`fp_dispatch_gh`, escaped opcodes)

The escaped opcode `0x1xx` is switched directly. G reuses the `Vfp` path with
`VAXFP_FBITS_G`; H uses the `Hfp` path. The low byte deliberately mirrors the
F range (e.g. `addg2 = 0x140` mirrors `addf2 = 0x40`; `movg = 0x150` mirrors
`movf = 0x50`). Coverage:

- **G arithmetic**: `addg2/3` `0x140/0x141`, `subg2/3` `0x142/0x143`,
  `mulg2/3` `0x144/0x145`, `divg2/3` `0x146/0x147`; `movg 0x150`, `cmpg 0x151`,
  `mnegg 0x152`, `tstg 0x153`.
- **G conversions**: `cvtgf 0x133`, `cvtfg 0x199`, `cvtbg/cvtwg/cvtlg`
  `0x14c/0x14d/0x14e`, `cvtgb/cvtgw/cvtgl/cvtrgl` `0x148/0x149/0x14a/0x14b`;
  `acbg 0x14f`, `polyg 0x155`, `emodg 0x154`.
- **H arithmetic**: `addh2/3` `0x160/0x161`, `subh2/3` `0x162/0x163`,
  `mulh2/3` `0x164/0x165`, `divh2/3` `0x166/0x167`; `movh 0x170`, `cmph 0x171`,
  `mnegh 0x172`, `tsth 0x173`.
- **H conversions**: `cvtbh/cvtwh/cvtlh` `0x16c/0x16d/0x16e`,
  `cvthb/cvthw/cvthl/cvthrl` `0x168/0x169/0x16a/0x16b`, `cvtfh 0x198`,
  `cvtdh 0x132`, `cvtgh 0x156`, `cvthf 0x1f6`, `cvthd 0x1f7`, `cvthg 0x176`;
  `acbh 0x16f`, `polyh 0x175`, `emodh 0x174`.
- **Octaword move/clear** riding the same escape: `clrh/clro 0x17c`,
  `movah/movao 0x17e`, `pushah/pushao 0x17f`, `movo 0x17d` (raw 16-byte move).

The `poly`/`emod`/`acb` semantics are the G/H analogues of §6.3, with `polyg`
leaving its result in `R0:R1`+`R2/R3` and `polyh` in `R0:R3`+`R4/R5`.

### 6.5 Floating short-literal operands

A short-literal operand specifier (`decode_opnd`, mode `< 4`) is a 6-bit value.
For an F/D/G/H operand it is *not* a small integer; it encodes
`exp<5:3>:frac<2:0>` denoting the positive value `(1 + frac/8) * 2^(exp - 1)`
(so literal `0` is `0.5`, literal `0x0c` is `1.5`). `decode_opnd` builds the
correct first longword per format — every VAX float keeps sign/exp/high-fraction
in that first longword and leaves the rest of the fraction zero, so only the
first longword differs by type (`val2..val4` stay 0):

```c
int frac = spec & 7, exp = (spec>>3) & 7;
if      (type==TYPG) o->val = ((exp+1024)<<4) | (frac<<1);   /* 11-bit exp, bias 1024; frac at <3:1> */
else if (type==TYPH) o->val = (exp+16384)     | (frac<<29);  /* 15-bit exp, bias 16384; frac in word1 <15:13> */
else                 o->val = ((exp+128)<<7)  | (frac<<4);   /* F/D: 8-bit exp, bias 128; frac at <6:4> */
```

These layouts are the pack-side mirror of the unpack shifts in §2.2, so the
literal reads back through `vfp_unpack_*`/`hfp_unpack` as the intended value.
See [01](01-guest-machine.md) for the general operand-decode path.

---

## 7. The vector processor

apsim implements the VAX vector architecture (as on the VAX 6000-400 / 9000):
sixteen vector registers, three control registers, and vector arithmetic /
logical / memory / compare / merge / iota instructions, all riding the `0xFD`
escape and all handled by `vec_dispatch`. Because at most one LWP runs at a time
under the GIL (see [06](06-lwp-gil-threads.md)), the vector state is a plain set
of file-scope globals, not per-LWP.

### 7.1 Architectural state

```c
uint64_t Vreg[16][64];   /* V0..V15, each 64 elements x 64 bits */
int      Vlr = 0;        /* Vector Length Register  (0..64)     */
uint64_t Vmr = 0;        /* Vector Mask Register    (bit i = element i) */
int      Vcr = 0;        /* Vector Count Register   (7-bit)     */
```

Each element is 64 bits wide: L and F ops use the low 32 bits, D and G use all
64. `VLR` bounds every element loop (`for i in 0..VLR`). `VMR` supplies the
per-element mask. `VCR` receives a produced count (from `iota`).

### 7.2 Processor-register moves and sync

Three opcodes take no control word:

- `mtvp regnum, src` (byte `0xa9`) — write a control register. `regnum`
  (`ops[0]`) selects it; `src` (`ops[1]`) is the value.
- `mfvp regnum, dst` (byte `0x31`) — read one into `dst` (`ops[1]`, a longword).
- `vsync` (byte `0xa8`) — a **no-op**: the simulator is single-threaded and
  in-order, so there is nothing to synchronize.

The `regnum` codes are an **apsim convention**, not the real VMS ones (the
comment: the real VMS codes "only matter for running genuine VMS vector
binaries, which is out of scope"):

| regnum | register |
|---:|---|
| 0 | VLR (clamped to 64) |
| 1 | VMR low 32 bits |
| 2 | VMR high 32 bits |
| 3 | VCR (7-bit) |

Because VMR is 64 bits but `mtvp`/`mfvp` move a longword, it is split into the
low/high halves at regnum 1/2.

### 7.3 The 16-bit vector control word

Every other vector instruction takes `ops[0]` as a 16-bit **vector control
word** (a normal read operand). It packs the register numbers and the masking
flags:

| bits | field | meaning |
|---:|---|---|
| 15 | MOE | Masked Operation Enable — when 1, only masked-in elements are processed |
| 14 | MTF | Match value — an element is "in" when `VMR<i> == MTF` |
| 13 | MI/EXC | mode/exception (present in the encoding; not used by apsim) |
| 12 | 0 | reserved |
| 11:8 | Va | first vector register |
| 7:4 | Vb | second vector register |
| 3:0 | Vc | destination register — **or** the compare-function code, for compares |

Decoded by `vec_dispatch` as:

```c
int cw = ops[0].val & 0xffff;
int Vc = cw & 0xf, Vb = (cw>>4) & 0xf, Va = (cw>>8) & 0xf;
int moe = (cw>>15) & 1, mtf = (cw>>14) & 1;
```

### 7.4 Element masking (MOE / MTF)

The masking predicate is one macro:

```c
#define VECON(i) (!moe || (((Vmr>>(i)) & 1) == (unsigned)mtf))
```

So element `i` is processed iff `MOE == 0` (masking disabled — all elements
`i < VLR` active) **or** `VMR<i> == MTF`. Elements that fail the predicate are
`continue`-skipped, so **they keep their prior `Vreg[Vc]` value** — disabled
elements are not zeroed. This `VECON` gate governs the arithmetic, logical,
shift, compare, and memory (load/store/gather/scatter) paths.

Two ops use the mask *directly* and ignore `MOE`: `iota` (compress by
`VMR<i>==MTF`) and `merge` (select by `VMR<i>==MTF`) — see §7.7.

### 7.5 Operand forms: VV and VS

For the arithmetic/logical/compare families the low opcode bit selects the
operand form, and bit-2..1 selects the data type:

```c
int vs = byte & 1;         /* 1 = vector-scalar (VS): scalar OP Vb -> Vc  */
int dt = (byte>>1) & 3;    /* 0 = L, 1 = G, 2 = F, 3 = D                  */
int grp = byte & 0xf8;     /* 0x80 add, 0x88 sub, 0xa0 mul, 0xa8 div, 0xc0 cmp */
```

For **VV** (even opcode) the two sources are `Va[i]` and `Vb[i]`. For **VS**
(odd opcode) the first source is a scalar from `ops[1]`, second is `Vb[i]`. The
scalar width follows the data type — 32-bit for L/F, 64-bit for G/D:

```c
uint64_t sc = vs ? ((dt==0 || dt==2) ? (uint64_t)ops[1].val
                                     : ((uint64_t)ops[1].val | ((uint64_t)ops[1].val2 << 32)))
                 : 0;
```

Float elements are unpacked/packed with `vec_unpack`/`vec_pack`, which map the
`dt` code to the matching `Vfp` routine, and `vec_fbits` maps it to the rounding
precision:

```c
static Vfp vec_unpack(uint64_t e, int dt){ if(dt==2) return vfp_unpack_f((uint32_t)e);
    if(dt==1) return vfp_unpack_g((uint32_t)e,(uint32_t)(e>>32)); return vfp_unpack_d((uint32_t)e,(uint32_t)(e>>32)); }
static int vec_fbits(int dt){ return dt==2 ? VAXFP_FBITS_F : dt==1 ? VAXFP_FBITS_G : VAXFP_FBITS_D; }
```

### 7.6 Arithmetic, logical, and shift

The main element loop (`for i in 0..VLR`, gated by `VECON`) has three branches:

1. **Longword logical / shift (`byte >= 0xc8`)** — `bis`/`bic`/`xor`/`srl`/`sll`.
   These are **longword-only and are NOT gated on `dt`.** This is a recent and
   important fix; the in-code comment records the bug it fixes:

   > These are always longword — the `(byte>>1)&3` "dt" is NOT a data type here
   > (bit 2 selects bis vs bic and srl vs sll), so it must not gate this path.
   > It previously read as F for bic (0xcc) and sll (0xe4), dropping them into
   > the float-divide branch below.

   The operation is selected by `byte & 0xfe`:

   | `byte & 0xfe` | op | result `z` |
   |---|---|---|
   | `0xc8` | `bis` (`vvbisl`/`vsbisl`) | `x \| y` |
   | `0xcc` | `bic` (`vvbicl`/`vsbicl`) | `y & ~x` — Vb AND NOT Va |
   | `0xe0` | `srl` | `x >> (y & 31)` |
   | `0xe4` | `sll` (`vvslll`/`vsslll`) | `x << (y & 31)` |
   | `0xe8` | `xor` | `x ^ y` |

   where `x = (uint32_t)a` (Va[i] or scalar) and `y = (uint32_t)b` (Vb[i]). The
   32-bit result is written into `Vc[i]<31:0>` while **Vb[i]<63:32> passes
   through** into the high half: `r = z | (b & 0xffffffff00000000)`. Before the
   fix, `dt=(byte>>1)&3` mis-derived a data type for these four opcodes:
   `bic` (`0xcc`) and `sll` (`0xe4`) both read as F and fell into the
   **float-divide** branch, and `bis`/`xor`/`srl` read as L and fell into
   integer-multiply — all silently wrong. The regression is pinned by
   `tests/vecbic.s`.

2. **Longword integer add/sub/mul (`dt == 0`)** — `z = grp==0x80 ? x+y :
   grp==0x88 ? x-y : x*y`, 32-bit, result zero-extended into the element.

3. **Float add/sub/mul/div (F/D/G, `dt != 0`)** — unpack both, apply
   `vfp_add`/`vfp_sub`/`vfp_mul`/`vfp_div` at `vec_fbits(dt)`, repack:

   ```c
   fr = grp==0x80 ? vfp_add(fa,fb,fbn) : grp==0x88 ? vfp_sub(fa,fb,fbn)
      : grp==0xa0 ? vfp_mul(fa,fb,fbn) :             vfp_div(fa,fb,fbn);
   ```

### 7.7 Compare, merge, iota

- **Compare (`grp == 0xc0`, bytes `0xc0`–`0xc7`)** writes into **VMR**, not a
  `Vc` register. The low control-word nibble is the comparison function code
  (an apsim convention: `1..6 = GTR/EQL/GEQ/LSS/NEQ/LEQ`). For each masked-in
  `i`, it compares `a` (Va[i] or scalar) with `Vb[i]` — integer compare when
  `dt==0`, else `vfp_cmp(vec_unpack(a),vec_unpack(b))` — evaluates the relation,
  and **sets or clears `VMR<i>`** accordingly. Elements failing `VECON` are left
  untouched. (Bytes `0xc8`+ are the logical/shift group of §7.6, *not*
  compares, because `0xc8 & 0xf8 = 0xc8 != 0xc0`.)

- **Merge (`0xee` VV, `0xef` VS)** writes every `i < VLR`: enabled elements
  (`VMR<i>==MTF`) take `Va[i]` (VV) or the scalar (VS), disabled elements take
  `Vb[i]`. Merge ignores `MOE` (it always consults the mask).

- **Iota (`0xed`)** produces a mask-compressed index vector: for each `i < VLR`
  with `VMR<i>==MTF`, it writes `i*stride` (stride from `ops[1]`) to the next
  packed slot of `Vc`, and stores the produced count into `VCR`. Also ignores
  `MOE`.

### 7.8 Memory: strided load/store and gather/scatter

Both memory families loop `i < VLR` under `VECON`, so masked-out elements are
neither read nor written.

- **Strided (`vldl 0x34`, `vldq 0x36`, `vstl 0x9c`, `vstq 0x9e`)** — address is
  `base + i*stride` (`base = ops[1].addr`, `stride = (int32_t)ops[2].val`). The
  `q` variants move 64 bits (two `r32`/`w32`), the `l` variants 32. `0x9c`/`0x9e`
  are the stores.

- **Gather/scatter (`vgathl 0x35`, `vgathq 0x37`, `vscatl 0x9d`, `vscatq 0x9f`)**
  — address is `base + Vb[i]` (per-element offsets from vector register `Vb`).
  Same `q`/`l` width split; `0x9d`/`0x9f` are the scatters.

### 7.9 Deferred / recognized-but-unimplemented

Two vector opcodes are recognized and return success without effect:

- `vsync 0xa8` — no-op (single-threaded, in-order).
- `vvcvt 0xec` — the convert-function codes live in a manual figure not in the
  reference text, so it is deferred (recognized, no-op) rather than guessed.

---

## 8. Testing and cross-references

The FP and vector paths are exercised by focused probes under
`vax11-apsim/tests/` (see [10 — Build and testing](10-build-and-testing.md) for
how probes are run and diffed):

- `fpfd.s` — F/D arithmetic, compares, and converts.
- `fpgh.s` — G/H arithmetic and converts.
- `fltlit.s` — floating short-literal decode for all four formats
  (literal `0` = 0.5, literal `0x0c` = 1.5), including the hand-encoded G/H
  literals.
- `ghslit.s` — G/H short-literal cases.
- `vec.s` — vector arithmetic / memory / compare / merge / iota.
- `vecbic.s` — the regression that pins the §7.6 `bic`/`sll` decode fix
  (longword-only, must not be gated on `dt`).

The correctness bar these tests defend is the one from §1: apsim, using this
softfloat, rebuilds the genuine tape `libnm.a` objects byte-for-byte, which the
former host-`double` path could not.

Related chapters: operand decode and the fetch/execute loop in
[01 — The guest machine](01-guest-machine.md); the integer/CISC instructions and
the 2-/3-operand and `acb` conventions in
[02 — Instruction set implementation](02-instruction-set.md); the build flags
and probe framework in [10 — Build and testing](10-build-and-testing.md).
