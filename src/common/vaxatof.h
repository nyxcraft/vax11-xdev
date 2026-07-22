/*
 * vaxatof.h -- bit-exact reproduction of 3BSD libc atof() (libc/gen/atofo.s),
 * evaluated in VAX D_floating arithmetic via vaxfp.h.  3BSD `as` converts every
 * floating literal by calling this atof(), so --std=3bsd must reproduce it
 * digit-for-digit: accumulate val = val*10 + digit (in D) while val < 2^56,
 * scale by 10^dpdig built with repeated *10 (with a single *1e21 shortcut),
 * then val*10^n or val/10^n.  The accumulated rounding of that chain -- NOT a
 * single correctly-rounded conversion -- is what the tape objects encode.
 */
#ifndef VAXATOF_H
#define VAXATOF_H
#include "vaxfp.h"

/* Returns the D_floating result as a Vfp (sig already rounded to 55 frac bits).
 * Callers pack to F (vfp_pack_f, = a following cvtdf) or D (vfp_pack_d). */
static Vfp vfp_atof(const char *p)
{
	Vfp val, r6, ten, one, big, L49, huge;
	int r9, sign, esign, r8, c, i=0;

	ten = vfp_from_long(10);
	one = vfp_from_long(1);
	big = vfp_from_u64_scaled(1ULL, 56, 0);			/* 2^56 */
	/* 1e21 = 5^21 * 2^21, exact in D (5^21 is 49 bits) */
	L49 = vfp_from_u64_scaled(476837158203125ULL, 21, 0);
	huge.cls = VFP_ROP; huge.sign=0; huge.exp=0; huge.sig=0;	/* reserved operand */

	c = p[i++];
	while(c==' ') c=p[i++];
	sign=0;
	if(c=='-'){ sign=1; c=p[i++]; }
	else if(c=='+'){ c=p[i++]; }

	val = vfp_zero(); r9=0;
	/* integer digits */
	for(;;){
		if(c<'0'||c>'9') break;
		if(vfp_cmp(val,big)<0){
			val = vfp_mul(val,ten,VAXFP_FBITS_D);
			val = vfp_add(val,vfp_from_long(c-'0'),VAXFP_FBITS_D);
		} else r9++;
		c=p[i++];
	}
	/* fractional digits */
	if(c=='.'){
		c=p[i++];
		for(;;){
			if(c<'0'||c>'9') break;
			if(vfp_cmp(val,big)<0){
				r9--;
				val = vfp_mul(val,ten,VAXFP_FBITS_D);
				val = vfp_add(val,vfp_from_long(c-'0'),VAXFP_FBITS_D);
			}
			c=p[i++];
		}
	}
	if(sign) val = vfp_neg(val);
	/* exponent */
	r8=0;
	if(c=='E'||c=='e'){
		esign=0; c=p[i++];
		if(c=='-'){ esign=1; c=p[i++]; }
		else if(c=='+'){ c=p[i++]; }
		for(;;){ if(c<'0'||c>'9') break; r8=r8*10+(c-'0'); c=p[i++]; }
		if(esign) r8=-r8;
	}
	r9 += r8;
	if(r9!=0){
		esign=0; if(r9<0){ esign=1; r9=-r9; }
		if(r9>38){
			if(esign) return vfp_zero();		/* underflow -> 0 */
			return sign ? vfp_neg(huge) : huge;	/* overflow -> reserved operand */
		}
		/* build 10^r9 (r6), with the exact 1e21 shortcut at r9==21 */
		r6 = one;
		for(;;){
			if(r9==0) break;
			if(r9==21){ r6=vfp_mul(r6,L49,VAXFP_FBITS_D); break; }
			r6=vfp_mul(r6,ten,VAXFP_FBITS_D); r9--;
		}
		val = esign ? vfp_div(val,r6,VAXFP_FBITS_D)
		            : vfp_mul(val,r6,VAXFP_FBITS_D);
	}
	return val;
}

#endif /* VAXATOF_H */
