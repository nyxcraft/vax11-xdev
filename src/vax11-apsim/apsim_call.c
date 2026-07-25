#include "apsim.h"

/* ---- calls / callg / ret ---------------------------------------------- *
 * VAX procedure call: push args (calls) or point at arg list (callg), build
 * a call frame [saved PSW+mask+regs+ap+fp+pc], set ap/fp, enter at
 * entry+2 (past the 2-byte register save mask).
 */

void
do_call(uint32_t dest, uint32_t arglist, int is_calls, uint32_t argcount)
{
	uint16_t mask = r16(dest);
	uint32_t sp = R[SP], i;
	int spa = sp & 3; /* stack-alignment bytes, recorded in frame */

	sp &= ~3u;

	/* push saved registers r11..r0 per mask: r11 highest address, r0 the
	 * lowest, so a ret restoring r0..r11 from low to high matches
	 */

	for (i = 12; i-- > 0;) {
		if (mask & (1u << i)) {
			sp -= 4;
			w32(sp, R[i]);
		}
	}

	sp -= 4;
	w32(sp, R[PC]); /* saved PC (return addr) */
	sp -= 4;
	w32(sp, R[FP]); /* saved FP */
	sp -= 4;
	w32(sp, R[AP]); /* saved AP */

	/* frame longword: SPA<31:30> | S<29> | mask<27:16> | saved PSW<15:0>.
	 *
	 * The saved PSW carries the trap enables, not just the condition codes:
	 * they are per-procedure state on the VAX and RET is what puts the
	 * caller's back.  T is saved as 0 -- the architecture excludes it from the
	 * frame (PSW<15:5> is stored and <4:0> written as zero), so a trace fault
	 * cannot be resumed into by a RET that did not expect it; apsim keeps the
	 * live T across the call instead, which is the same observable behaviour
	 * for a program that is stepping itself.
	 */
	sp -= 4;
	w32(sp, ((uint32_t)spa << 30) | ((uint32_t)(is_calls ? 1 : 0) << 29) |
		((uint32_t)(mask & 0xfff) << 16) | (PswTrap & (PSW_IV | PSW_FU | PSW_DV)));
	sp -= 4;
	w32(sp, 0); /* condition-handler longword (0) */
	R[FP] = sp; /* fp points at the condition-handler word */
	R[AP] = arglist;
	R[SP] = sp;
	/* The entry mask is not only a register-save list: bit 13 is IV and bit 14
	 * is DV, so a procedure declares in its own first word whether integer and
	 * decimal overflow trap inside it.  That is the architectural route by
	 * which these traps get enabled -- a compiler emits it (f77's -C, Ada, PL/I
	 * checked arithmetic); no program has to execute a BISPSW.  FU is cleared
	 * on entry, having no entry-mask bit, and the condition codes with it. */
	PswTrap &= ~(PSW_IV | PSW_FU | PSW_DV);
	PswTrap |= (mask & 0x2000) ? PSW_IV : 0;
	PswTrap |= (mask & 0x4000) ? PSW_DV : 0;
	CC_N = CC_Z = CC_V = CC_C = 0;
	R[PC] = dest + 2;	       /* enter past the 2-byte register-save mask */

	(void)argcount; /* unused: the count is in guest memory via AP; do_ret reads it off the stack */
}

void
do_ret(void)
{
	uint32_t sp = R[FP];
	uint32_t frameword;
	uint16_t mask;
	int spa, s;
	uint32_t i;

	sp += 4; /* skip condition-handler longword */
	frameword = r32(sp);
	sp += 4;
	mask = (frameword >> 16) & 0x0fff;
	spa = (frameword >> 30) & 3;
	s = (frameword >> 29) & 1;

	/* RET restores the PSW from the frame's low 16 bits: the condition codes
	 * (C,V,Z,N = bits 0..3) and the IV/FU/DV trap enables (bits 5..7).
	 * do_call writes the condition-code bits as 0, so a normal return clears
	 * NZVC rather than leaking the callee's codes; the trap enables it writes
	 * for real, so a callee whose entry mask turned overflow trapping on does
	 * not leave it on in its caller when it returns. */
	CC_C = (frameword >> 0) & 1;
	CC_V = (frameword >> 1) & 1;
	CC_Z = (frameword >> 2) & 1;
	CC_N = (frameword >> 3) & 1;
	PswTrap = (PswTrap & PSW_T) | (frameword & (PSW_IV | PSW_FU | PSW_DV));
	R[AP] = r32(sp);
	sp += 4;
	R[FP] = r32(sp);
	sp += 4;
	R[PC] = r32(sp);
	sp += 4;

	for (i = 0; i < 12; i++) {
		if (mask & (1u << i)) {
			R[i] = r32(sp);
			sp += 4;
		}
	}

	sp += spa; /* undo calls' longword alignment */

	if (s) {   /* calls: remove the arg count word + args */
		uint32_t n = r32(sp) & 0xff;

		sp += 4 + 4 * n;
	}

	R[SP] = sp;
}

/* ---- helpers for setting integer condition codes ---------------------- */
void
setNZ(int32_t v)
{
	CC_N = v < 0;
	CC_Z = v == 0;
}

/* sign-extend by type width to 64 for overflow checks */
int64_t
sext64(uint32_t v, int type)
{
	if (type == TYPB)
		return (int8_t)v;

	if (type == TYPW)
		return (int16_t)v;

	return (int32_t)v;
}

uint32_t
maskby(uint32_t v, int type)
{
	if (type == TYPB)
		return v & 0xff;

	if (type == TYPW)
		return v & 0xffff;

	return v;
}

/* ---- packed decimal + editpc (4.1 printf %d/%e/%f go through these) ----- *
 * A packed decimal string of `len' digits occupies len/2+1 bytes: two
 * digits per byte, most-significant digit first (a leading zero pads the
 * first byte's high nibble when `len' is even), and the sign in the low
 * nibble of the last byte (0xC/0xA/0xE/0xF
 * positive, 0xB/0xD negative).
 */

int
packed_digit(uint32_t addr, int len, int i /*0=MS*/)
{
	int nbytes = len / 2 + 1, d = len - 1 - i, ni = d + 1, bi = nbytes - 1 - ni / 2, b = rb(addr + bi);

	return (ni & 1) ? (b >> 4) & 0xf : b & 0xf;
}

int
packed_sign_neg(uint32_t addr, int len)
{
	int s = rb(addr + len / 2) & 0xf;

	return (s == 0x0b || s == 0x0d);
}

/* read a packed-decimal string as a signed 64-bit integer (values wider than
 * ~18 digits overflow -- rare; the same practical limit as cvtlp above).
 */

int64_t
packed_to_i64(uint32_t addr, int len)
{
	int64_t v = 0;
	int k;

	for (k = 0; k < len; k++)
		v = v * 10 + packed_digit(addr, len, k);

	return packed_sign_neg(addr, len) ? -v : v;
}

/* val is 64-bit so the intermediate 17-digit packed values the float path
 * builds (e.g. 1.5e16) don't overflow; the real cvtlp instruction still
 * passes a 32-bit longword, which promotes cleanly.
 */

void
cvtlp(int64_t val, int len, uint32_t dst)
{
	int nbytes = len / 2 + 1, i, neg = val < 0;
	uint64_t a = neg ? (uint64_t)(-val) : (uint64_t)val;

	for (i = 0; i < nbytes; i++)
		wb(dst + i, 0);

	wb(dst + nbytes - 1, neg ? 0x0d : 0x0c); /* sign nibble */

	for (i = 0; i < len; i++) {		 /* i=0 => least significant */
		int ni = i + 1, bi = nbytes - 1 - ni / 2, dig = a % 10;

		a /= 10;
		unsigned char b = rb(dst + bi);
		wb(dst + bi, (ni & 1) ? (b & 0x0f) | (dig << 4) : (b & 0xf0) | dig);
	}

	/* CC after cvtlp: N=neg&&nonzero, Z=zero, V=digits lost (a!=0) */
	CC_N = neg && (val != 0);
	CC_Z = (val == 0);
	CC_V = (a != 0);
	CC_C = 0;
}

void
editpc(int len, uint32_t src, uint32_t patt, uint32_t dst)
{
	int neg = packed_sign_neg(src, len);
	int signif = 0, srci = 0, zero = 1, k;
	unsigned char fill = 0x20, plus = 0x20, minus = '-', signch;
	uint32_t dp = dst;
	int b;

	for (k = 0; k < len; k++) {
		if (packed_digit(src, len, k))
			zero = 0;
	}

	signch = neg ? minus : plus;

	for (;;) {
		b = rb(patt++);

		if (b == 0x00)
			break; /* EO$END */

		if (b == 0x01) {
			if (!signif) {
				wb(dp++, signch);
				signif = 1;
			}

			continue;
		} /* END_FLOAT */

		if (b == 0x02) {
			signif = 0;
			continue;
		} /* CLEAR_SIGNIF */

		if (b == 0x03) {
			signif = 1;
			continue;
		} /* SET_SIGNIF */

		if (b == 0x04) {
			wb(dp++, signch);
			continue;
		} /* STORE_SIGN */

		if (b == 0x40) {
			fill = rb(patt++);
			continue;
		} /* LOAD_FILL */

		if (b == 0x41) {
			signch = rb(patt++);
			continue;
		} /* LOAD_SIGN */

		if (b == 0x42) {
			int c = rb(patt++);

			plus = c;

			if (!neg)
				signch = c;

			continue;
		} /* LOAD_PLUS */

		if (b == 0x43) {
			int c = rb(patt++);

			minus = c;

			if (neg)
				signch = c;

			continue;
		} /* LOAD_MINUS */

		if (b == 0x44) {
			int c = rb(patt++);

			wb(dp++, signif ? c : fill);
			continue;
		} /* INSERT */

		if (b == 0x45) {
			(void)rb(patt++);
			continue;
		} /* BLANK_ZERO (approx) */

		if ((b & 0xf0) == 0x80) {
			int n = b & 0xf;

			while (n--)
				wb(dp++, fill);

			continue;
		} /* FILL */

		if ((b & 0xf0) == 0x90) {
			int n = b & 0xf;

			while (n-- && srci < len) { /* MOVE */
				int dig = packed_digit(src, len, srci++);

				if (dig)
					signif = 1;

				wb(dp++, signif ? '0' + dig : fill);
			}

			continue;
		}

		if ((b & 0xf0) == 0xa0) {
			int n = b & 0xf;

			while (n-- && srci < len) { /* FLOAT */
				int dig = packed_digit(src, len, srci++);

				if (dig && !signif) {
					wb(dp++, signch);
					signif = 1;
				}

				wb(dp++, signif ? '0' + dig : fill);
			}

			continue;
		}

		/* unknown operator: stop defensively */
		break;
	}

	R[0] = 0;
	R[1] = src;
	R[2] = 0;
	R[3] = patt;
	R[4] = 0;
	R[5] = dp;
	CC_N = neg && !zero;
	CC_Z = zero;
	CC_V = 0;
	CC_C = signif;
}
