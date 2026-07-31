/*
 * vaxfp.h -- bit-exact VAX F_floating / D_floating software arithmetic.
 *
 * Host-independent integer softfloat: every operation reproduces the VAX
 * hardware result bit-for-bit, regardless of the host's own float format.
 * Shared by the cross `as` (--std=3bsd must reproduce 3BSD's atof, which is
 * a chain of muld2/addd2/divd2 -- see libc/gen/atofo.s) and by apsim (whose
 * host-`double` FP is 3 mantissa bits short of VAX D and so did NOT reproduce
 * the genuine tape libnm.a objects).
 *
 * Format (VAX, words stored low-first / "PDP-endian"):
 *   F: sign(1) exp(8, excess-128) frac(23)   value = (-1)^s (1.frac) 2^(exp-128)
 *   D: sign(1) exp(8, excess-128) frac(55)      "  , the leading 1 is hidden
 *   exp==0,sign==0 -> +0.0 ;  exp==0,sign==1 -> reserved operand (a fault)
 *
 * Rounding: VAX rounds by adding a 1 at the bit just below the retained LSB
 * and truncating -> round-to-nearest, ties away from zero (on the magnitude).
 * Only the guard bit matters (the discarded tail never changes the direction),
 * so no sticky bit is tracked.
 *
 * Internal unpacked form Vfp: value = (-1)^sign * sig * 2^exp with the 64-bit
 * sig normalized so bit 63 == 1 (i.e. sig in [2^63, 2^64)).  F and D unpack to
 * the same shape (both bias 129 relative to this normalization); they differ
 * only in how many fraction bits survive rounding (23 vs 55).
 */
#ifndef VAXFP_H
#define VAXFP_H
#include <stdint.h>

#define VFP_ZERO 0
#define VFP_NORM 1
#define VFP_ROP  2		/* reserved operand */

typedef struct { int cls; int sign; int exp; uint64_t sig; } Vfp;

#define VAXFP_FBITS_F 23
#define VAXFP_FBITS_D 55
#define VAXFP_FBITS_G 52	/* G_floating: 11-bit exp (bias 1024), 52-bit frac */
/* H_floating (128-bit: 15-bit exp bias 16384, 112-bit frac) lives in Hfp below. */

/* ---- unpack ---------------------------------------------------------- */
static Vfp vfp_unpack_f(uint32_t f)
{
	Vfp x; int s=(f>>15)&1, e=(f>>7)&0xff;
	uint32_t frac=((f&0x7f)<<16)|(f>>16);
	x.sign=s;
	if(e==0){ x.cls = s?VFP_ROP:VFP_ZERO; x.exp=0; x.sig=0; return x; }
	x.cls=VFP_NORM;
	x.sig=((uint64_t)1<<63) | ((uint64_t)frac<<40);
	x.exp=e-192;			/* (1.frac)*2^(e-129) = sig*2^(e-129-63) */
	return x;
}
static Vfp vfp_unpack_d(uint32_t lo, uint32_t hi)
{
	Vfp x; int s=(lo>>15)&1, e=(lo>>7)&0xff;
	uint64_t frac = ((uint64_t)(lo&0x7f)<<48) | ((uint64_t)(lo>>16)<<32)
		      | ((uint64_t)(hi&0xffff)<<16) | (hi>>16);
	x.sign=s;
	if(e==0){ x.cls = s?VFP_ROP:VFP_ZERO; x.exp=0; x.sig=0; return x; }
	x.cls=VFP_NORM;
	x.sig=((uint64_t)1<<63) | (frac<<8);
	x.exp=e-192;
	return x;
}
static Vfp vfp_unpack_g(uint32_t lo, uint32_t hi)
{
	Vfp x; int s=(lo>>15)&1, e=(lo>>4)&0x7ff;	/* 11-bit exponent */
	uint64_t frac = ((uint64_t)(lo&0xf)<<48) | ((uint64_t)(lo>>16)<<32)
		      | ((uint64_t)(hi&0xffff)<<16) | (hi>>16);	/* 52-bit frac */
	x.sign=s;
	if(e==0){ x.cls = s?VFP_ROP:VFP_ZERO; x.exp=0; x.sig=0; return x; }
	x.cls=VFP_NORM;
	x.sig=((uint64_t)1<<63) | (frac<<11);		/* hidden 1 at bit63 */
	x.exp=e-1088;					/* (1.frac)2^(e-1025) = sig*2^(e-1025-63) */
	return x;
}

/* ---- round a normalized 64-bit sig to `fbits` fraction bits ----------
 * bit63 is the hidden 1; retained = bits [63 : 63-fbits]; guard = next bit.
 * Adds the guard bit and truncates (VAX round-half-away); a rounding carry
 * that overflows bit63 renormalizes (sig=2^63, exp++). */
static void vfp_round_sig(uint64_t *sigp, int *expp, int fbits)
{
	int drop = 63 - fbits;			/* low bits discarded (D:8, F:40) */
	uint64_t sig = *sigp;
	if(drop>0){
		uint64_t guard = (uint64_t)1 << (drop-1);
		uint64_t r = sig + guard;
		if(r < sig){			/* carried out of bit63 */
			r = ((uint64_t)1<<63) | (r>>1);
			*expp += 1;
		}
		r &= ~(((uint64_t)1<<drop)-1);	/* truncate */
		*sigp = r;
	}
}

/* ---- pack (rounds to the given precision) ---------------------------- */
/* The *_ovf pack variants report through *ovf whether the rounded result did not
 * fit the format: +1 too large (floating overflow), -1 too small (floating
 * underflow).  Both are FAULTS on the VAX -- the destination is left untouched
 * and the instruction traps -- so the caller needs to know before it stores
 * anything; the saturated value returned alongside +1 is what the old
 * always-store path produced and is never used once the fault is raised.
 *
 * Underflow is reported even though the value returned with it, a clean +0, is
 * the architecturally CORRECT result whenever PSW<FU> is clear (the usual case,
 * and what every caller below wants).  It is a fault only when the program has
 * asked for one, which is a decision this layer cannot make -- so it reports and
 * lets the caller decide.  Note the zero is unsigned: the VAX has no negative
 * zero, and the old code produced one here by carrying the sign bit into an
 * otherwise-zero encoding -- which is the reserved-operand pattern (sign=1,
 * exp=0), so a small enough negative product became a value that faults on the
 * next instruction to read it.
 *
 * The plain names remain as wrappers for callers that cannot fault (constant
 * folding in the assembler, and the CC-only paths). */
static uint32_t vfp_pack_f_ovf(Vfp x, int *ovf)
{
	uint64_t sig; int exp, e;
	*ovf=0;
	if(x.cls==VFP_ZERO) return x.sign?0x00008000u:0;   /* keep sign? VAX +0 only */
	if(x.cls==VFP_ROP)  return 0x00008000u;		   /* reserved operand */
	sig=x.sig; exp=x.exp;
	vfp_round_sig(&sig,&exp,VAXFP_FBITS_F);
	e = exp + 192;
	/* The value returned on overflow is a DEAD placeholder: every caller checks
	 * *ovf and faults (RESERVED/overflow) before storing, and the vector path
	 * overwrites r with vec_default_result, so these bits are never observed.
	 * (They are not a valid max-magnitude encoding -- see vfp_pack_{d,g}_ovf. */
	if(e>255){ *ovf=1; return x.sign?0xffff8000u:0xffff7f00u; } /* overflow: dead, see above */
	if(e<1){  *ovf=-1; return 0; }			   /* underflow -> +0 */
	{ uint32_t frac=(uint32_t)((sig>>40)&0x7fffff);
	  uint32_t bits=((uint32_t)x.sign<<15)|((uint32_t)e<<7)|((frac>>16)&0x7f);
	  bits |= (frac&0xffff)<<16;
	  return bits; }
}
static uint32_t vfp_pack_f(Vfp x){ int o; return vfp_pack_f_ovf(x,&o); }
static void vfp_pack_d_ovf(Vfp x, uint32_t *lo, uint32_t *hi, int *ovf)
{
	uint64_t sig; int exp, e;
	*ovf=0;
	if(x.cls==VFP_ZERO){ *lo=x.sign?0x8000u:0; *hi=0; return; }
	if(x.cls==VFP_ROP){ *lo=0x8000u; *hi=0; return; }
	sig=x.sig; exp=x.exp;
	vfp_round_sig(&sig,&exp,VAXFP_FBITS_D);
	e = exp + 192;
	if(e>255){ *ovf=1; *lo=x.sign?0xffff8000u:0xffff7f00u; *hi=0xffffffffu; return; }
	if(e<1){ *ovf=-1; *lo=0; *hi=0; return; }
	{ uint64_t frac=(sig>>8)&(((uint64_t)1<<55)-1);
	  *lo=((uint32_t)x.sign<<15)|((uint32_t)e<<7)|((uint32_t)(frac>>48)&0x7f);
	  *lo|=((uint32_t)(frac>>32)&0xffff)<<16;
	  *hi=((uint32_t)(frac>>16)&0xffff)|((uint32_t)(frac&0xffff)<<16); }
}
static void vfp_pack_d(Vfp x, uint32_t *lo, uint32_t *hi){ int o; vfp_pack_d_ovf(x,lo,hi,&o); }
static void vfp_pack_g_ovf(Vfp x, uint32_t *lo, uint32_t *hi, int *ovf)
{
	uint64_t sig; int exp, e;
	*ovf=0;
	if(x.cls==VFP_ZERO){ *lo=x.sign?0x8000u:0; *hi=0; return; }
	if(x.cls==VFP_ROP){ *lo=0x8000u; *hi=0; return; }
	sig=x.sig; exp=x.exp;
	vfp_round_sig(&sig,&exp,VAXFP_FBITS_G);
	e = exp + 1088;
	if(e>2047){ *ovf=1; *lo=x.sign?0xffff8000u:0xfff0u; *hi=0xffffffffu; return; }
	if(e<1){ *ovf=-1; *lo=0; *hi=0; return; }
	{ uint64_t frac=(sig>>11)&(((uint64_t)1<<52)-1);
	  *lo=((uint32_t)x.sign<<15)|((uint32_t)e<<4)|((uint32_t)(frac>>48)&0xf);
	  *lo|=((uint32_t)(frac>>32)&0xffff)<<16;
	  *hi=((uint32_t)(frac>>16)&0xffff)|((uint32_t)(frac&0xffff)<<16); }
}
static void vfp_pack_g(Vfp x, uint32_t *lo, uint32_t *hi){ int o; vfp_pack_g_ovf(x,lo,hi,&o); }

/* ---- constructors ---------------------------------------------------- */
static Vfp vfp_zero(void){ Vfp x; x.cls=VFP_ZERO; x.sign=0; x.exp=0; x.sig=0; return x; }

/* value = (-1)^sign * mag * 2^scale, mag a nonzero 64-bit integer */
static Vfp vfp_from_u64_scaled(uint64_t mag, int scale, int sign)
{
	Vfp x; int sh;
	if(mag==0) return vfp_zero();
	x.cls=VFP_NORM; x.sign=sign&1;
	sh=0; while(!(mag&((uint64_t)1<<63))){ mag<<=1; sh++; }
	x.sig=mag;
	/* original value = mag_in * 2^scale; mag_in = mag>>sh (we shifted left sh) */
	x.exp = scale - sh;		/* value = sig * 2^(scale-sh) */
	return x;
}
static Vfp vfp_from_long(int32_t v)
{
	if(v==0) return vfp_zero();
	if(v<0) return vfp_from_u64_scaled((uint64_t)(-(int64_t)v),0,1);
	return vfp_from_u64_scaled((uint64_t)v,0,0);
}
static Vfp vfp_neg(Vfp a){ if(a.cls!=VFP_ZERO) a.sign^=1; return a; }

/* ---- compare: -1 if a<b, 0 if a==b, +1 if a>b (VAX cmpd/cmpf) -------- */
static int vfp_cmp(Vfp a, Vfp b)
{
	int za=(a.cls==VFP_ZERO), zb=(b.cls==VFP_ZERO); /* booleans; int, not double (all-integer softfloat) */
	if(za&&zb) return 0;
	if(za) return b.sign?1:-1;
	if(zb) return a.sign?-1:1;
	if(a.sign!=b.sign) return a.sign?-1:1;
	{ int c;
	  if(a.exp!=b.exp) c = a.exp<b.exp?-1:1;
	  else c = a.sig<b.sig?-1:(a.sig>b.sig?1:0);
	  return a.sign? -c : c; }
}

/* ---- multiply (rounded to fbits) ------------------------------------- */
static Vfp vfp_mul(Vfp a, Vfp b, int fbits)
{
	Vfp r; __uint128_t p; uint64_t sig; int exp;
	if(a.cls==VFP_ROP||b.cls==VFP_ROP){ r.cls=VFP_ROP; r.sign=0; r.exp=0; r.sig=0; return r; }
	if(a.cls==VFP_ZERO||b.cls==VFP_ZERO) return vfp_zero();
	r.cls=VFP_NORM; r.sign=a.sign^b.sign;
	p=(__uint128_t)a.sig*(__uint128_t)b.sig;	/* in [2^126,2^128) */
	exp=a.exp+b.exp;
	if(p>>127){ sig=(uint64_t)(p>>64); exp+=64; }
	else      { sig=(uint64_t)(p>>63); exp+=63; }
	vfp_round_sig(&sig,&exp,fbits);
	r.sig=sig; r.exp=exp; return r;
}
/* ---- divide (rounded to fbits) --------------------------------------- */
static Vfp vfp_div(Vfp a, Vfp b, int fbits)
{
	Vfp r; __uint128_t num,q; uint64_t sig; int exp;
	if(a.cls==VFP_ROP||b.cls==VFP_ROP||b.cls==VFP_ZERO){ r.cls=VFP_ROP; r.sign=0; r.exp=0; r.sig=0; return r; }
	if(a.cls==VFP_ZERO) return vfp_zero();
	r.cls=VFP_NORM; r.sign=a.sign^b.sign;
	num=(__uint128_t)a.sig<<64;
	q=num/(__uint128_t)b.sig;		/* in (2^63,2^65) */
	exp=a.exp-b.exp-64;
	if(q>>64){ sig=(uint64_t)(q>>1); exp+=1; }
	else       sig=(uint64_t)q;
	vfp_round_sig(&sig,&exp,fbits);
	r.sig=sig; r.exp=exp; return r;
}
/* ---- add / subtract (rounded to fbits) -------------------------------
 * Align in a 128-bit window: the larger operand's sig sits at bits[127:64]
 * (<<64), the smaller is shifted down by the exponent difference so its bits
 * land in the correct relative position (anything past bit 0 falls off -- it
 * is below the result's guard, which VAX ignores). */
static Vfp vfp_add(Vfp a, Vfp b, int fbits)
{
	Vfp r; int diff, M; __uint128_t A,B,S; uint64_t sig; int exp;
	if(a.cls==VFP_ROP||b.cls==VFP_ROP){ r.cls=VFP_ROP; r.sign=0; r.exp=0; r.sig=0; return r; }
	if(a.cls==VFP_ZERO) return b;
	if(b.cls==VFP_ZERO) return a;
	if(a.exp<b.exp){ Vfp t=a; a=b; b=t; }	/* a has the larger exponent */
	diff=a.exp-b.exp;
	/* Place a.sig at bits[126:63] (<<63, leaving bit127 as add carry room);
	 * b.sig aligned down by the exponent difference.  value = S * 2^(a.exp-63). */
	A=(__uint128_t)a.sig<<63;
	B=(diff<127)?(((__uint128_t)b.sig<<63)>>diff):0;
	if(a.sign==b.sign){ S=A+B; r.sign=a.sign; }		/* no 128-bit overflow */
	else if(A>=B){ S=A-B; r.sign=a.sign; }
	else { S=B-A; r.sign=b.sign; }
	if(S==0) return vfp_zero();
	/* normalize: bring the MSB (position M) to bit63 of a 64-bit sig. */
	M=127; while((S>>M)==0) M--;
	sig = (M>=63) ? (uint64_t)(S>>(M-63)) : (uint64_t)(S<<(63-M));
	exp = a.exp + M - 126;		/* value = sig*2^exp (see A placement above) */
	vfp_round_sig(&sig,&exp,fbits);
	r.cls=VFP_NORM; r.sig=sig; r.exp=exp;
	return r;
}
static Vfp vfp_sub(Vfp a, Vfp b, int fbits){ return vfp_add(a, vfp_neg(b), fbits); }

/* ---- convert to a 32-bit integer (cvtgl/cvtrgl etc.): roundf=0 truncates
 * toward zero, roundf=1 rounds to nearest (VAX round-half-away). --------- */
/* Convert to a 32-bit integer, reporting through *ovf whether the value was
 * outside the destination's range.  A VAX float->integer convert must set V on
 * such a conversion (and store the low-order bits); without the flag the caller
 * could not tell a saturated result from a real one. */
static int32_t vfp_to_long_ovf(Vfp v, int roundf, int *ovf)
{
	uint64_t sig; int sh;
	*ovf = 0;
	if(v.cls!=VFP_NORM) return 0;
	sig=v.sig; sh = -v.exp;			/* |v| = sig * 2^(-sh), sig in [2^63,2^64) */
	if(sh<=0){ *ovf=1; return v.sign ? (int32_t)0x80000000 : (int32_t)0x7fffffff; }
	if(sh>=64){ int r = (roundf && sh==64 && (sig>>63)) ? 1 : 0; return v.sign?-r:r; }
	{ uint64_t ip = sig>>sh;
	  if(roundf && ((sig>>(sh-1))&1)) ip++;
	  if(ip > (v.sign ? 0x80000000ULL : 0x7fffffffULL)) *ovf = 1;
	  /* Negate in UNSIGNED and convert once.  The old `-(int32_t)ip' is
	   * undefined at exactly the value it most needs to get right: the most
	   * negative longword, ip = 2^31, where the conversion yields INT32_MIN
	   * and negating that overflows int.  That is not an edge the guest has
	   * to contrive -- it is cvtfl of -2147483648.0, an in-range result.
	   * Unsigned negation is defined modular arithmetic and the two's
	   * complement bit pattern is the answer wanted.  (Found by
	   * tests/fuzz/fuzz_vaxfp.c under UBSan on its first run.) */
	  return (int32_t)(v.sign ? (uint32_t)0 - (uint32_t)ip : (uint32_t)ip); }
}


/* ---- convert D<->F (re-round the same value to the other precision) --- */
static Vfp vfp_round_to(Vfp x, int fbits)
{ uint64_t sig=x.sig; int exp=x.exp; if(x.cls==VFP_NORM){ vfp_round_sig(&sig,&exp,fbits); x.sig=sig; x.exp=exp; } return x; }

/* ======================================================================
 * H_floating (128-bit): sign(1) exp(15, bias 16384) frac(112).  Needs a
 * 128-bit significand, so it has its own Hfp type + ops (kept separate from
 * the 64-bit Vfp path above, which stays validated for F/D/G).  value =
 * (-1)^sign * sig * 2^exp with the __uint128_t sig normalized so bit127==1.
 * Words are PDP-endian: v0..v3 are the four little-endian longwords; within
 * v0, word0 = sign(bit15)+exp(bits14-0), no fraction; frac starts at word1.
 * ====================================================================== */
#define VAXFP_FBITS_H 111		/* 112 frac bits incl. hidden -> 111 below the point */
typedef struct { int cls; int sign; int exp; __uint128_t sig; } Hfp;

static Hfp hfp_unpack(uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3)
{
	Hfp x; int s=(v0>>15)&1, e=v0&0x7fff;
	/* seven 16-bit fraction words, most-significant first */
	uint32_t w1=v0>>16, w2=v1&0xffff, w3=v1>>16, w4=v2&0xffff, w5=v2>>16, w6=v3&0xffff, w7=v3>>16;
	__uint128_t frac = ((__uint128_t)w1<<96)|((__uint128_t)w2<<80)|((__uint128_t)w3<<64)
		| ((__uint128_t)w4<<48)|((__uint128_t)w5<<32)|((__uint128_t)w6<<16)|w7;
	x.sign=s;
	if(e==0){ x.cls = s?VFP_ROP:VFP_ZERO; x.exp=0; x.sig=0; return x; }
	x.cls=VFP_NORM;
	x.sig = ((__uint128_t)1<<127) | (frac<<15);	/* hidden 1 at bit127, frac at 126..15 */
	x.exp = e - 16512;				/* (1.frac)2^(e-16385) = sig*2^(e-16385-127) */
	return x;
}
static Hfp hfp_zero(void){ Hfp x; x.cls=VFP_ZERO; x.sign=0; x.exp=0; x.sig=0; return x; }
static Hfp hfp_neg(Hfp a){ if(a.cls!=VFP_ZERO) a.sign^=1; return a; }

/* round a normalized 128-bit sig (bit127=1) to 112 significant bits (VAX
 * round-half-away: add the guard bit at 127-112=bit15, truncate). */
static void hfp_round(__uint128_t *sigp, int *expp)
{
	__uint128_t sig=*sigp, guard=(__uint128_t)1<<14, r=sig+guard;   /* bit just below LSB(bit15) */
	if(r < sig){ r=((__uint128_t)1<<127)|(r>>1); *expp+=1; }
	r &= ~(((__uint128_t)1<<15)-1);
	*sigp=r;
}
static void hfp_pack_ovf(Hfp x, uint32_t *v0,uint32_t *v1,uint32_t *v2,uint32_t *v3, int *ovf)
{
	__uint128_t sig; int exp,e;
	*ovf=0;
	if(x.cls!=VFP_NORM){ *v0=(x.cls==VFP_ROP||x.sign)?0x8000u:0; *v1=*v2=*v3=0; return; }
	sig=x.sig; exp=x.exp; hfp_round(&sig,&exp); e=exp+16512;
	if(e>0x7fff){ *ovf=1; *v0=x.sign?0xffff8000u:0xfff8u; *v1=*v2=*v3=0xffffffffu; return; }
	if(e<1){ *ovf=-1; *v0=0; *v1=*v2=*v3=0; return; }
	{ __uint128_t frac=(sig>>15)&((((__uint128_t)1)<<112)-1);
	  uint32_t w1=(uint32_t)(frac>>96)&0xffff, w2=(uint32_t)(frac>>80)&0xffff, w3=(uint32_t)(frac>>64)&0xffff,
	           w4=(uint32_t)(frac>>48)&0xffff, w5=(uint32_t)(frac>>32)&0xffff, w6=(uint32_t)(frac>>16)&0xffff, w7=(uint32_t)frac&0xffff;
	  *v0 = ((uint32_t)x.sign<<15)|((uint32_t)e) | (w1<<16);
	  *v1 = w2 | (w3<<16); *v2 = w4 | (w5<<16); *v3 = w6 | (w7<<16); }
}
static void hfp_pack(Hfp x, uint32_t *v0,uint32_t *v1,uint32_t *v2,uint32_t *v3)
{ int o; hfp_pack_ovf(x,v0,v1,v2,v3,&o); }
static Hfp hfp_from_long(int32_t v)
{ Hfp x; uint64_t m; int sh;
  if(v==0) return hfp_zero();
  x.cls=VFP_NORM; x.sign=v<0; m=v<0?(uint64_t)(-(int64_t)v):(uint64_t)v;
  sh=0; while(!(m&((uint64_t)1<<63))){ m<<=1; sh++; }  /* normalize m: bit63 set */
  x.sig=(__uint128_t)m<<64;			/* bit127 set; sig = m<<64 */
  x.exp=-sh-64;					/* value = sig*2^exp = m*2^(-sh) = |v| */
  return x; }
static int hfp_cmp(Hfp a, Hfp b)
{ int za=(a.cls==VFP_ZERO), zb=(b.cls==VFP_ZERO); int c;
  if(za&&zb) return 0;
  if(za) return b.sign?1:-1;
  if(zb) return a.sign?-1:1;
  if(a.sign!=b.sign) return a.sign?-1:1;
  if(a.exp!=b.exp) c=a.exp<b.exp?-1:1; else c=a.sig<b.sig?-1:(a.sig>b.sig?1:0);
  return a.sign?-c:c; }

static Hfp hfp_mul(Hfp a, Hfp b)
{ Hfp r; if(a.cls==VFP_ROP||b.cls==VFP_ROP){r.cls=VFP_ROP;r.sign=0;r.exp=0;r.sig=0;return r;}
  if(a.cls==VFP_ZERO||b.cls==VFP_ZERO) return hfp_zero();
  r.cls=VFP_NORM; r.sign=a.sign^b.sign;
  { uint64_t al=(uint64_t)a.sig, ah=(uint64_t)(a.sig>>64), bl=(uint64_t)b.sig, bh=(uint64_t)(b.sig>>64);
    __uint128_t ll=(__uint128_t)al*bl, lh=(__uint128_t)al*bh, hl=(__uint128_t)ah*bl, hh=(__uint128_t)ah*bh;
    __uint128_t mid=lh+hl+(ll>>64), phi=hh+(mid>>64);   /* phi = top 128 bits of the 256-bit product */
    int exp=a.exp+b.exp;
    __uint128_t sig;
    if(phi>>127){ sig=phi; exp+=128; }               /* product in [2^254,2^256): MSB bit255->127 */
    else       { sig=(phi<<1)|((mid>>63)&1); exp+=127; }  /* MSB bit254 */
    hfp_round(&sig,&exp); r.sig=sig; r.exp=exp; }
  return r; }

static Hfp hfp_add(Hfp a, Hfp b)
{ Hfp r; int diff,M; __uint128_t A,B,S,bit; int e0;
  if(a.cls==VFP_ROP||b.cls==VFP_ROP){r.cls=VFP_ROP;r.sign=0;r.exp=0;r.sig=0;return r;}
  if(a.cls==VFP_ZERO) return b;
  if(b.cls==VFP_ZERO) return a;
  if(a.exp<b.exp){ Hfp t=a;a=b;b=t; }
  diff=a.exp-b.exp;
  /* align a at bit126 (leave bit127 for add carry); anything shifted past bit0 is lost (below guard) */
  A=a.sig>>1; B=(diff<127)?((b.sig>>1)>>diff):0; e0=a.exp;
  if(a.sign==b.sign){ S=A+B; r.sign=a.sign; }
  else if(A>=B){ S=A-B; r.sign=a.sign; } else { S=B-A; r.sign=b.sign; }
  if(S==0) return hfp_zero();
  M=127; bit=(__uint128_t)1<<127; while(!(S&bit)){ S<<=1; M--; }  /* normalize MSB to bit127 */
  /* A=a.sig>>1 represents a.value at exponent e0+1, so S is at e0+1; then the
   * normalizing left-shift of (127-M) lowers the exponent by that much. */
  r.cls=VFP_NORM; r.sig=S; r.exp = e0 + 1 - (127 - M);
  { __uint128_t sig=r.sig; int exp=r.exp; hfp_round(&sig,&exp); r.sig=sig; r.exp=exp; }
  return r; }
static Hfp hfp_sub(Hfp a, Hfp b){ return hfp_add(a, hfp_neg(b)); }

static Hfp hfp_div(Hfp a, Hfp b)
{ Hfp r; if(a.cls==VFP_ROP||b.cls==VFP_ROP||b.cls==VFP_ZERO){r.cls=VFP_ROP;r.sign=0;r.exp=0;r.sig=0;return r;}
  if(a.cls==VFP_ZERO) return hfp_zero();
  r.cls=VFP_NORM; r.sign=a.sign^b.sign;
  /* Bit-by-bit long division producing a 128-bit quotient q ~= (a.sig/b.sig)*2^127.
   * The remainder stays < den (< 2^128); `carry` holds the bit that a <<1 would
   * push past bit127, so the true remainder is (carry<<128)|rem. */
  { __uint128_t rem=a.sig, den=b.sig, q=0; int exp=a.exp-b.exp, i, carry=0;
    for(i=0;i<128;i++){
        if(carry || rem>=den){ rem-=den; q=(q<<1)|1; } else q<<=1;
        carry=(int)(rem>>127); rem<<=1;
    }
    if(!(q & ((__uint128_t)1<<127))){ q<<=1; exp--; }	/* q_true in (0.5,1): normalize */
    exp-=127;						/* q ~= q_true * 2^127 */
    hfp_round(&q,&exp); r.sig=q; r.exp=exp; }
  return r; }

static int32_t hfp_to_long_ovf(Hfp v, int roundf, int *ovf)
{ __uint128_t sig; int sh;
  *ovf = 0;
  if(v.cls!=VFP_NORM) return 0;
  sig=v.sig; sh=-v.exp;   /* |v| = sig*2^(-sh), sig in [2^127,2^128) */
  if(sh<=0){ *ovf=1; return v.sign?(int32_t)0x80000000:(int32_t)0x7fffffff; }
  if(sh>=128){ int rr=(roundf&&sh==128&&(sig>>127))?1:0; return v.sign?-rr:rr; }
  { __uint128_t ip=sig>>sh; if(roundf && ((sig>>(sh-1))&1)) ip++;
    if(ip > (__uint128_t)(v.sign ? 0x80000000ULL : 0x7fffffffULL)) *ovf = 1;
    /* same as vfp_to_long_ovf above: negate unsigned, convert once */
    return (int32_t)(v.sign ? (uint32_t)0 - (uint32_t)ip : (uint32_t)ip); }
}

/* H <-> F/D/G: move the value between the 128-bit and 64-bit significand forms
 * (caller rounds to the target precision via vfp_round_to / hfp_round). */
static Vfp hfp_to_vfp(Hfp h)
{ Vfp x; x.cls=h.cls; x.sign=h.sign; x.exp=h.exp+64; x.sig=(uint64_t)(h.sig>>64); return x; }
static Hfp vfp_to_hfp(Vfp v)
{ Hfp x; x.cls=v.cls; x.sign=v.sign; x.exp=v.exp-64; x.sig=(__uint128_t)v.sig<<64; return x; }

#endif /* VAXFP_H */
