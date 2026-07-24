/* Integer-ALU self-checking probe.
 *
 * Exercises the integer ALU instructions and self-checks the arithmetic
 * result AND the N/Z/V/C condition codes for representative cases.  Every
 * expected value is derived by hand from VAX architecture semantics
 * (two's-complement wrap; C = carry/borrow out of the type MSB for add/sub;
 * V = signed overflow; N = result<0; Z = result==0; logical ops leave C
 * unchanged and clear V), NOT copied from apsim output.
 *
 * r11 holds the current test id; a failure exits with that id as the code so
 * the failing test is identifiable.  Prints exactly "ok\n" and exits 0 on
 * success.  All long branches to `fail` use the jump (j*) forms.
 *
 * Flags are checked right after the op (branches don't disturb CC); the
 * cmpl that validates the numeric result comes last since it rewrites CC.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ---- ADD ---- */

	/* 1: addl2 3+2=5 ; V=0 C=0 */
	movl	$1,r11
	movl	$3,r0
	addl2	$2,r0
	jcs	fail			/* no carry out */
	jvs	fail			/* no overflow */
	cmpl	r0,$5
	jneq	fail

	/* 2: addl2 0x7fffffff+1 -> 0x80000000 ; V=1 N=1 C=0 */
	movl	$2,r11
	movl	$0x7fffffff,r0
	addl2	$1,r0
	jvc	fail			/* signed overflow */
	jgeq	fail			/* result negative (N=1) */
	jcs	fail			/* 0x7fffffff+1 has no carry out (C=0) */
	cmpl	r0,$0x80000000
	jneq	fail

	/* 3: addl2 0xffffffff+1 -> 0 ; C=1 Z=1 V=0 (-1+1) */
	movl	$3,r11
	movl	$0xffffffff,r0
	addl2	$1,r0
	jcc	fail			/* carry out of bit 31 (C=1) */
	jneq	fail			/* result 0 (Z=1) */
	jvs	fail			/* -1+1 no signed overflow */
	cmpl	r0,$0
	jneq	fail

	/* 4: addw2 0x7fff+1 -> 0x8000 ; V=1 N=1 C=0 (word width) */
	movl	$4,r11
	movl	$0x7fff,r0
	addw2	$1,r0
	jvc	fail
	jgeq	fail			/* 0x8000 as word is negative */
	jcs	fail
	cmpl	r0,$0x8000
	jneq	fail

	/* 5: addb2 0x7f+1 -> 0x80 ; V=1 N=1 C=0 (byte width) */
	movl	$5,r11
	movl	$0x7f,r0
	addb2	$1,r0
	jvc	fail
	jgeq	fail			/* 0x80 as byte is negative */
	jcs	fail
	cmpl	r0,$0x80
	jneq	fail

	/* 6: addb2 0xff+1 -> 0x00 ; C=1 Z=1 V=0 */
	movl	$6,r11
	movl	$0xff,r0
	addb2	$1,r0
	jcc	fail			/* byte carry out */
	jneq	fail			/* result 0 */
	jvs	fail
	cmpl	r0,$0
	jneq	fail

	/* 7: addl3 100+23=123 ; V=0 */
	movl	$7,r11
	addl3	$100,$23,r0
	jvs	fail
	cmpl	r0,$123
	jneq	fail

	/* 8: addl3 0x7fffffff+1 -> 0x80000000 ; V=1 (3-operand overflow path) */
	movl	$8,r11
	addl3	$1,$0x7fffffff,r0
	jvc	fail
	cmpl	r0,$0x80000000
	jneq	fail

	/* ---- SUB ---- */

	/* 9: subl2 10-3=7 ; C=0 V=0 */
	movl	$9,r11
	movl	$10,r0
	subl2	$3,r0
	jcs	fail			/* no borrow */
	jvs	fail
	cmpl	r0,$7
	jneq	fail

	/* 10: subl2 3-10=-7 ; C=1(borrow) N=1 V=0 */
	movl	$10,r11
	movl	$3,r0
	subl2	$10,r0
	jcc	fail			/* borrow -> C=1 */
	jgeq	fail			/* negative */
	jvs	fail
	cmpl	r0,$-7
	jneq	fail

	/* 11: subl2 0x80000000-1 -> 0x7fffffff ; V=1 N=0 C=0 */
	movl	$11,r11
	movl	$0x80000000,r0
	subl2	$1,r0
	jvc	fail
	jlss	fail			/* positive (N=0) */
	jcs	fail			/* unsigned 0x80000000 >= 1, no borrow */
	cmpl	r0,$0x7fffffff
	jneq	fail

	/* 12: subb2 0x80-1 -> 0x7f ; V=1(-128-1) N=0 C=0 */
	movl	$12,r11
	movl	$0x80,r0
	subb2	$1,r0
	jvc	fail
	jlss	fail
	jcs	fail
	cmpl	r0,$0x7f
	jneq	fail

	/* 13: subb3 min=3 sub=5 -> -2=0xfe byte ; C=1(borrow) N=1 V=0 */
	movl	$13,r11
	clrl	r0			/* clear upper bytes for clean cmpl */
	subb3	$5,$3,r0
	jcc	fail			/* 3<5 -> borrow */
	jgeq	fail			/* 0xfe byte negative */
	jvs	fail
	cmpl	r0,$0xfe
	jneq	fail

	/* 14: subl3 min=100 sub=30 -> 70 ; V=0 C=0 */
	movl	$14,r11
	subl3	$30,$100,r0
	jcs	fail
	jvs	fail
	cmpl	r0,$70
	jneq	fail

	/* ---- MUL ---- */

	/* 15: mull2 6*7=42 ; V=0 C=0 */
	movl	$15,r11
	movl	$6,r0
	mull2	$7,r0
	jvs	fail
	jcs	fail			/* mul always clears C */
	cmpl	r0,$42
	jneq	fail

	/* 16: mull2 -6*7=-42 ; N=1 V=0 */
	movl	$16,r11
	movl	$-6,r0
	mull2	$7,r0
	jgeq	fail			/* negative */
	jvs	fail
	cmpl	r0,$-42
	jneq	fail

	/* 17: mull2 0x10000*0x10000=2^32 -> low long 0 ; V=1 Z=1 */
	movl	$17,r11
	movl	$0x10000,r0
	mull2	$0x10000,r0
	jvc	fail			/* product doesn't fit -> V=1 */
	jneq	fail			/* low longword 0 */
	cmpl	r0,$0
	jneq	fail

	/* 18: mull3 6*7=42 (3-operand) */
	movl	$18,r11
	mull3	$6,$7,r0
	jvs	fail
	cmpl	r0,$42
	jneq	fail

	/* 19: mulb2 5*6=30 ; V=0 */
	movl	$19,r11
	movl	$5,r0
	mulb2	$6,r0
	jvs	fail
	cmpl	r0,$30
	jneq	fail

	/* 20: mulb2 0x10*0x10=0x100 -> byte 0 ; V=1 Z=1 */
	movl	$20,r11
	movl	$0x10,r0
	mulb2	$0x10,r0
	jvc	fail			/* 256 doesn't fit signed byte */
	jneq	fail			/* low byte 0 */
	cmpl	r0,$0
	jneq	fail

	/* 21: mulw2 100*3=300 ; V=0 */
	movl	$21,r11
	movl	$100,r0
	mulw2	$3,r0
	jvs	fail
	cmpl	r0,$300
	jneq	fail

	/* 22: mulw2 0x100*0x100=0x10000 -> word 0 ; V=1 Z=1 */
	movl	$22,r11
	movl	$0x100,r0
	mulw2	$0x100,r0
	jvc	fail
	jneq	fail
	cmpl	r0,$0
	jneq	fail

	/* ---- DIV ---- */

	/* 23: divl2 100/7=14 (truncates toward zero) ; V=0 */
	movl	$23,r11
	movl	$100,r0
	divl2	$7,r0
	jvs	fail
	cmpl	r0,$14
	jneq	fail

	/* 24: divl2 -100/7=-14 (trunc toward zero) ; N=1 V=0 */
	movl	$24,r11
	movl	$-100,r0
	divl2	$7,r0
	jvs	fail
	jgeq	fail
	cmpl	r0,$-14
	jneq	fail

	/* 25: divl2 INT_MIN/-1 -> unrepresentable ; V=1, no SIGFPE, dst unchanged */
	movl	$25,r11
	movl	$0x80000000,r0
	divl2	$-1,r0
	jvc	fail			/* V=1 */
	cmpl	r0,$0x80000000
	jneq	fail

	/* 26: divl3 100/7=14 (3-operand: divl3 divisor,dividend,dst) */
	movl	$26,r11
	divl3	$7,$100,r0
	jvs	fail
	cmpl	r0,$14
	jneq	fail

	/* ---- LOGICAL: BIS(OR) BIC(AND-NOT) XOR ---- */

	/* 27: bisl2 0x0f0f | 0xf0f0 = 0xffff ; V=0 N=0 */
	movl	$27,r11
	movl	$0x0f0f,r0
	bisl2	$0xf0f0,r0
	jvs	fail
	cmpl	r0,$0xffff
	jneq	fail

	/* 28: bisl3 0x1 | 0x80000000 = 0x80000001 ; N=1 V=0 */
	movl	$28,r11
	bisl3	$0x80000000,$0x1,r0
	jvs	fail
	jgeq	fail			/* bit 31 set -> negative */
	cmpl	r0,$0x80000001
	jneq	fail

	/* 29: bicl2 0xffff & ~0x0f0f = 0xf0f0 ; V=0 */
	movl	$29,r11
	movl	$0xffff,r0
	bicl2	$0x0f0f,r0
	jvs	fail
	cmpl	r0,$0xf0f0
	jneq	fail

	/* 30: bicl3 0xffffffff & ~0xffffffff = 0 ; Z=1 V=0 */
	movl	$30,r11
	bicl3	$0xffffffff,$0xffffffff,r0
	jvs	fail
	jneq	fail			/* Z=1 */
	cmpl	r0,$0
	jneq	fail

	/* 31: xorl2 0xff00 ^ 0x0ff0 = 0xf0f0 ; V=0 */
	movl	$31,r11
	movl	$0xff00,r0
	xorl2	$0x0ff0,r0
	jvs	fail
	cmpl	r0,$0xf0f0
	jneq	fail

	/* 32: xorl3 0xffffffff ^ 0x7fffffff = 0x80000000 ; N=1 V=0 */
	movl	$32,r11
	xorl3	$0x7fffffff,$0xffffffff,r0
	jvs	fail
	jgeq	fail
	cmpl	r0,$0x80000000
	jneq	fail

	/* ---- MCOM / MNEG ---- */

	/* 33: mcoml 0 -> 0xffffffff ; N=1 Z=0 V=0 */
	movl	$33,r11
	mcoml	$0,r0
	jvs	fail
	jgeq	fail
	cmpl	r0,$-1
	jneq	fail

	/* 34: mcoml 0xffffffff -> 0 ; Z=1 V=0 */
	movl	$34,r11
	mcoml	$0xffffffff,r0
	jvs	fail
	jneq	fail
	cmpl	r0,$0
	jneq	fail

	/* 35: mnegl 7 -> -7 ; N=1 V=0 C=1(result nonzero) */
	movl	$35,r11
	mnegl	$7,r0
	jvs	fail
	jgeq	fail
	jcc	fail			/* mneg sets C when result != 0 */
	cmpl	r0,$-7
	jneq	fail

	/* 36: mnegl INT_MIN -> 0x80000000 ; V=1 (no positive twin) */
	movl	$36,r11
	mnegl	$0x80000000,r0
	jvc	fail
	cmpl	r0,$0x80000000
	jneq	fail

	/* 37: mnegb 5 -> -5 = 0xfb byte ; N=1 V=0 C=1 */
	movl	$37,r11
	clrl	r0
	mnegb	$5,r0
	jvs	fail
	jgeq	fail
	jcc	fail
	cmpl	r0,$0xfb
	jneq	fail

	/* ---- INC / DEC ---- */

	/* 38: incl 5 -> 6 ; V=0 C=0 */
	movl	$38,r11
	movl	$5,r0
	incl	r0
	jvs	fail
	jcs	fail			/* result nonzero -> no carry out */
	cmpl	r0,$6
	jneq	fail

	/* 39: incl 0xffffffff -> 0 ; C=1 Z=1 V=0 */
	movl	$39,r11
	movl	$0xffffffff,r0
	incl	r0
	jcc	fail			/* carry out (wrap to 0) */
	jneq	fail
	jvs	fail
	cmpl	r0,$0
	jneq	fail

	/* 40: incl 0x7fffffff -> 0x80000000 ; V=1 N=1 C=0 */
	movl	$40,r11
	movl	$0x7fffffff,r0
	incl	r0
	jvc	fail
	jgeq	fail
	jcs	fail
	cmpl	r0,$0x80000000
	jneq	fail

	/* 41: decl 0 -> -1 ; C=1(borrow) N=1 V=0 */
	movl	$41,r11
	clrl	r0
	decl	r0
	jcc	fail			/* operand 0 -> borrow */
	jgeq	fail
	jvs	fail
	cmpl	r0,$-1
	jneq	fail

	/* 42: decl 0x80000000 -> 0x7fffffff ; V=1 N=0 C=0 */
	movl	$42,r11
	movl	$0x80000000,r0
	decl	r0
	jvc	fail
	jlss	fail
	jcs	fail			/* operand nonzero -> no borrow */
	cmpl	r0,$0x7fffffff
	jneq	fail

	/* ---- ADWC / SBWC (add/sub with carry) ---- */

	/* 43: adwc with C=1: 100+50+1=151 ; C=0 V=0.  Carry set via -1+1. */
	movl	$43,r11
	movl	$-1,r0
	addl2	$1,r0			/* r0=0, C=1 */
	movl	$100,r1			/* movl preserves C */
	adwc	$50,r1			/* 100+50+1 = 151 */
	jcs	fail			/* 151 fits, no carry out */
	jvs	fail
	cmpl	r1,$151
	jneq	fail

	/* 44: adwc carry propagation: 0xffffffff+0+1 -> 0 ; C=1 Z=1 V=0 */
	movl	$44,r11
	movl	$-1,r0
	addl2	$1,r0			/* C=1 */
	movl	$0xffffffff,r1
	adwc	$0,r1			/* -1+0+1 = 0, carry out */
	jcc	fail			/* carry out -> C=1 */
	jneq	fail			/* Z=1 */
	jvs	fail
	cmpl	r1,$0
	jneq	fail

	/* 45: sbwc with C=1: 100-30-1=69 ; C=0 V=0 */
	movl	$45,r11
	movl	$-1,r0
	addl2	$1,r0			/* C=1 */
	movl	$100,r1
	sbwc	$30,r1			/* 100-30-1 = 69 */
	jcs	fail			/* no borrow */
	jvs	fail
	cmpl	r1,$69
	jneq	fail

	/* 46: sbwc borrow: 10-20-1=-11 ; C=1 N=1 V=0 */
	movl	$46,r11
	movl	$-1,r0
	addl2	$1,r0			/* C=1 */
	movl	$10,r1
	sbwc	$20,r1			/* 10-20-1 = -11, borrow */
	jcc	fail			/* borrow -> C=1 */
	jgeq	fail			/* negative */
	jvs	fail
	cmpl	r1,$-11
	jneq	fail

	/* ---- BIT (AND test, no store) ---- */

	/* 47: bitl 0x0f & 0xf0 = 0 ; Z=1 V=0 */
	movl	$47,r11
	movl	$0xf0,r0
	bitl	$0x0f,r0
	jvs	fail
	jneq	fail			/* Z=1 */
	cmpl	r0,$0xf0		/* bitl must NOT modify the operand */
	jneq	fail

	/* 48: bitl 0x80000000 & 0xffffffff = 0x80000000 ; N=1 Z=0 */
	movl	$48,r11
	movl	$0xffffffff,r0
	bitl	$0x80000000,r0
	jeql	fail			/* not zero */
	jgeq	fail			/* result high bit set -> N=1 */
	cmpl	r0,$0xffffffff		/* operand unchanged */
	jneq	fail

	/* ---- ASHL (arithmetic shift; negative count = right) ---- */

	/* 49: ashl left 1<<4 = 16 ; V=0 (no significant bits lost) */
	movl	$49,r11
	ashl	$4,$1,r0
	jvs	fail
	cmpl	r0,$16
	jneq	fail

	/* 50: ashl left 0xf<<28 = 0xf0000000 ; N=1 */
	movl	$50,r11
	ashl	$28,$0xf,r0
	jgeq	fail			/* result negative */
	cmpl	r0,$0xf0000000
	jneq	fail

	/* 51: ashl right (negative count) -16 >> 1 = -8 arithmetic ; N=1 */
	movl	$51,r11
	movl	$-16,r1
	ashl	$-1,r1,r0
	jgeq	fail
	cmpl	r0,$-8
	jneq	fail

	/* 52: ashl right 0x100 >> 4 = 0x10 ; V=0 */
	movl	$52,r11
	ashl	$-4,$0x100,r0
	jvs	fail
	cmpl	r0,$0x10
	jneq	fail

	/* ---- ROTL (rotate left; count taken mod 32) ---- */

	/* 53: rotl 0x12345678 by 4 = 0x23456781 ; N=0 V=0 */
	movl	$53,r11
	rotl	$4,$0x12345678,r0
	jvs	fail
	jlss	fail
	cmpl	r0,$0x23456781
	jneq	fail

	/* 54: rotl 0x8 by 28 = 0x80000000 ; N=1 */
	movl	$54,r11
	rotl	$28,$0x8,r0
	jgeq	fail
	cmpl	r0,$0x80000000
	jneq	fail

	/* 55: rotl by negative count -4 == rotate left 28 == rotate right 4 */
	movl	$55,r11
	rotl	$-4,$0x23456781,r0
	cmpl	r0,$0x12345678
	jneq	fail

	/* 56: addb3 1+0x7f -> 0x80 byte (3-operand) ; V=1 N=1 C=0 */
	movl	$56,r11
	clrl	r0
	addb3	$1,$0x7f,r0
	jvc	fail
	jgeq	fail			/* 0x80 as byte is negative */
	jcs	fail
	cmpl	r0,$0x80
	jneq	fail

	/* ---- success: write(1,"ok\n",3), exit(0) ---- */
	movl	$3,al
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	r11,r0			/* exit code = failing test id */
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
