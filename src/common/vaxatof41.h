/*
 * vaxatof41.h -- bit-faithful reproduction of 4.1BSD libc atof() (atof.s).
 *
 * The genuine 4.0/4.1 assembler reads floating constants with the C library
 * atof()  (asscan.c:  fltval.dvalue = atof(fltchr)),  which on a VAX is the
 * hand-written assembly routine  libc/gen/atof.s.  That routine:
 *
 *   1. accumulates the decimal mantissa into a 63-bit integer (r0,r1) and a
 *      decimal exponent (r5);
 *   2. scales the integer by 10^exp using integer multiply / divide, with a
 *      remainder-based rounding of its own on the divide path;
 *   3. converts the resulting  integer * 2^binexp  to D_floating via
 *      cvtld / muld2 / addd2 (which rounds the <=62-bit integer to the 55-bit
 *      D mantissa) and finishes with ldexp (an exact power-of-two scale).
 *
 * Its rounding is NOT a correctly-rounded decimal conversion (strtod/strtold):
 * on hard-to-round constants it differs by one ULP.  To make our default
 * (4bsd) float output byte-identical to the genuine 4.0/4.1 assembler we
 * reproduce atof.s here exactly, in integer arithmetic plus the bit-exact VAX
 * softfloat (vaxfp.h) for the final integer -> D_floating step.  NO host
 * floating point is used.
 *
 * Reference: 4.1BSD /usr/src/lib/libc/vax/gen/atof.s  (labels sk/ad/ex/su/sd/cm
 * are cited below against the steps they reproduce).
 */
#ifndef VAXATOF41_H
#define VAXATOF41_H
#include <stdint.h>
#include "vaxfp.h"

/*
 * Reproduce atof.s and return the D_floating value as its two a.out longwords
 * (*msw = first/low-address longword with sign+exp, *lsw = second).  The final
 * ldexp scale -- including its overflow (-> huge) and underflow (-> zero)
 * results (libc/gen/ldexp.s) -- is reproduced here so the emitted bytes match
 * the genuine assembler even on out-of-range constants.  For a .float the
 * caller re-rounds this D result to F (cvtdf); see asscan.c.
 */
static void vax_atof41(const char *s, uint32_t *msw, uint32_t *lsw)
{
	const unsigned char *p = (const unsigned char *)s;
	uint64_t m = 0;			/* r0,r1: 63-bit mantissa accumulator */
	int      e = 0;			/* r5: decimal exponent               */
	int      r2 = 0;		/* binary exponent built during scaling */
	int      msign = 0, esign = 0, decpt = 0;
	int      c;

	/* sk0: skip leading whitespace -- blank, or control chars 8..13 */
	for (;;) {
		c = *p;
		if (c == ' ' || (c >= 8 && c <= 13)) { p++; continue; }
		break;
	}
	/* optional mantissa sign */
	if (*p == '+') p++;
	else if (*p == '-') { msign = 1; p++; }

	/* ad0..ad4: accumulate mantissa digits, tracking the decimal point.
	 * When the accumulator can no longer hold another digit without
	 * overflowing 63 bits (high longword >= 214748364) the digit is
	 * dropped and the decimal exponent bumped instead. */
	for (;;) {
		c = *p;
		if (c >= '0' && c <= '9') {
			if ((uint32_t)(m >> 32) >= 214748364u)
				e++;			/* ad1: accumulator full */
			else
				m = m * 10u + (uint32_t)(c - '0');
			if (decpt) e--;			/* ad2: fractional digit */
			p++;
			continue;
		}
		if (c == '.' && !decpt) { decpt = 1; p++; continue; }
		break;			/* other char (incl a 2nd '.') ends mantissa */
	}

	/* ad5..ex7: optional exponent  e|E [sign] digits */
	if (*p == 'e' || *p == 'E') {
		int r6 = 0;
		p++;
		if (*p == '+') p++;
		else if (*p == '-') { esign = 1; p++; }
		for (;;) {
			c = *p;
			if (c < '0' || c > '9') break;
			if (r6 < 214748364) r6 = r6 * 10 + (c - '0');
			p++;
		}
		if (esign) r6 = -r6;
		e += r6;
	}
	/* ex5..ex7: force the exponent into [-100,100] so scaling terminates */
	if (e < -100) e = -100;
	if (e >  100) e =  100;

	/* atof.s tests the mantissa before applying the sign, so a zero
	 * mantissa returns +0.0 regardless of a leading '-'. */
	if (m == 0) { *msw = 0u; *lsw = 0u; return; }

	if (e > 0) {
		/* su0/su1: scale up -- multiply by 10, e times.  ashq keeps the
		 * accumulator from overflowing before each *5; the *2 that
		 * completes *10 is charged to the binary exponent r2. */
		while (e > 0) {
			while ((uint32_t)(m >> 32) >= 429496729u) { m >>= 1; r2++; }
			m = m * 5u;
			r2++;
			e--;
		}
	} else if (e < 0) {
		/* sd0..sd4: scale down -- divide by 10, |e| times. */
		do {
			/* sd1/sd2: normalize left until bit 62 (the high bit below
			 * the sign) is set, to keep maximum precision in the
			 * divide.  atof.s shifts 30 at a time when it can; the
			 * per-bit loop yields the identical m and r2. */
			while (!(m & ((uint64_t)1 << 62))) { m <<= 1; r2--; }
			/* sd3: divide the 64-bit (r1:r0) by 10 with a +2 rounding
			 * bias.  High longword / 5 (quotient q1, remainder rem1);
			 * low half combines rem1<<32 + r0 + 2, divided by 10 then
			 * doubled (== /5) with the final remainder rounding up. */
			{
				uint32_t r1 = (uint32_t)(m >> 32);
				uint32_t r0 = (uint32_t)m;
				uint32_t q1 = r1 / 5u;
				uint32_t rem1 = r1 % 5u;
				uint64_t lowdiv = (uint64_t)rem1 * 0x100000000ULL
						+ (uint64_t)r0 + 2u;
				uint32_t q0 = (uint32_t)(lowdiv / 10u) * 2u;
				if ((uint32_t)(lowdiv % 10u) >= 5u) q0++;
				m = ((uint64_t)q1 << 32) | q0;
			}
			r2--;			/* the /2 that makes /5 into /10 */
			e++;
		} while (e < 0);
	}

	/* cm0: if the value still occupies 63 bits (bit 62 set), throw away the
	 * low bit (a straight truncation, not a round) and bump the exponent --
	 * we will not need that bit and it keeps the mantissa <= 62 bits. */
	if (m & ((uint64_t)1 << 62)) { m >>= 1; r2++; }

	/* cm1..cm2: convert the integer m to a D_floating mantissa.  atof.s
	 * splits m into two 31-bit halves, converts each exactly (cvtld) and
	 * recombines with muld2/addd2, which rounds the <=62-bit integer to the
	 * 55-bit D mantissa (VAX round-half-away).  vfp_from_u64_scaled(m,0)
	 * plus vfp_pack_d rounds identically; the pack cannot over/underflow
	 * here (m < 2^62). */
	{
		Vfp mant = vfp_from_u64_scaled(m, 0, msign);
		uint32_t lo, hi;
		int be;
		vfp_pack_d(mant, &lo, &hi);

		/* ldexp(mantissa, r2): scale by 2^r2 (libc/gen/ldexp.s).  Add r2
		 * to the biased exponent; <=0 underflows to zero, >=256 overflows
		 * to the sign-adjusted largest magnitude ("huge"); otherwise the
		 * exponent is reinserted (an exact power-of-two scale). */
		be = ((lo >> 7) & 0xff) + r2;
		if (be <= 0) {			/* under: clrd -> +0 (both signs) */
			*msw = 0u; *lsw = 0u;
		} else if (be >= 256) {		/* over: huge = 0x7fff ffff ffff ffff */
			*msw = msign ? 0xffffffffu : 0xffff7fffu;
			*lsw = 0xffffffffu;
		} else {			/* ld1: insv exponent back into r0 */
			*msw = (lo & ~((uint32_t)0xff << 7)) | ((uint32_t)be << 7);
			*lsw = hi;
		}
	}
}

#endif /* VAXATOF41_H */
