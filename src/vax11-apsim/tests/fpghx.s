/* The G/H_floating tail: the opcodes the suite never executed.
 *
 * tests/opcov.sh reported these as unreached -- the two-operand G/H arithmetic,
 * the compare-and-branch, EMOD and POLY in both formats, the D/F <-> H
 * converts, and the octaword address forms.  Every one of them is implemented,
 * so "never executed" means "never checked": a wrong operand order or a
 * truncated H_floating result would have sat there indefinitely.
 *
 *   G: 1 subg2   2 divg2   3 acbg   4 emodg   5 polyg
 *   H: 6 subh2   7 mulh2   8 divh2  9 acbh   10 emodh  11 polyh
 *   converts: 12 cvtfh  13 cvthf  14 cvtdh  15 cvthd  16 F round trip
 *   address:  17 movah  18 pushah
 *
 * Every expected value is derived independently -- an exact small-integer
 * result, an algebraic identity, or an address equality -- never from what
 * apsim printed.  The two-operand forms are where operand order is easy to get
 * backwards, so each is checked against a NON-commutative case (2.0-0.5 and
 * 3.0/2.0, not x-x or x/x).
 *
 * Operand order, as the architecture defines it and fpgh.s already pins for the
 * three-operand forms:  subX2 a,b -> b = b - a;  divX2 a,b -> b = b / a.
 * ACBx limit,add,index,displ: index += add, then branch while the index has not
 * passed the limit (<= for a positive addend).
 * POLY tbl holds the HIGHEST-order coefficient first: {2.0,3.0} at x=2 is
 * 2.0*x + 3.0 = 7.0, left in r0:r1 (G) or r0:r3 (H).
 * EMOD mulr,mulrx,muld,int.wl,fract: splits the product; with a zero extension
 * 1.5 * 4.0 is exactly 6.0, so the integer part is 6 and the fraction 0.0.
 *
 * Register discipline follows fpgh.s: G results in r0:r1, H results in r0:r3,
 * G references in r4:r5 and H references in r6:r9, so a multi-register value is
 * never clobbered by what it is compared against.  POLY clobbers r0-r5, so
 * nothing live is kept there across one.  r11 = check id, returned as the exit
 * status on failure.  Prints exactly "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	movg	$0g2.0,ptblg		/* poly coefficients: 2.0*x + 3.0 */
	movg	$0g3.0,ptblg+8
	movh	$0h2.0,ptblh
	movh	$0h3.0,ptblh+16

	/* ---- G_floating two-operand arithmetic ---- */

	/* 1: subg2  2.0 -= 0.5 == 1.5   (dst = dst - src, not src - dst) */
	movl	$1,r11
	movg	$0g2.0,r0
	subg2	$0g0.5,r0
	cmpg	r0,$0g1.5
	jneq	fail

	/* 2: divg2  3.0 /= 2.0 == 1.5   (dst = dst / src) */
	movl	$2,r11
	movg	$0g3.0,r0
	divg2	$0g2.0,r0
	cmpg	r0,$0g1.5
	jneq	fail

	/* 3: acbg  0.0 step 1.0 to limit 3.0 runs the body four times
	 * (indices 1,2,3 branch back; 4 passes the limit and falls through) */
	movl	$3,r11
	clrl	r10			/* iteration counter */
	movg	$0g0.5,r0		/* index: 0.5, so the steps land off zero */
	subg2	$0g0.5,r0		/* ... = 0.0, built without a cvt */
1:	incl	r10
	acbg	$0g3.0,$0g1.0,r0,1b
	cmpl	r10,$4
	jneq	fail
	cmpg	r0,$0g4.0		/* and the index really did reach 4.0 */
	jneq	fail

	/* 4: emodg  1.5 * 4.0 with no multiplier extension is exactly 6.0 */
	movl	$4,r11
	emodg	$0g1.5,$0,$0g4.0,eint,efrac
	cmpl	eint,$6
	jneq	fail
	movg	efrac,r0
	tstg	r0
	jneq	fail			/* an exact product leaves no fraction */

	/* 5: polyg  2.0*x + 3.0 at x = 2.0 is 7.0 */
	movl	$5,r11
	polyg	$0g2.0,$1,ptblg
	movg	$0g3.5,r4		/* 7.0 built as 3.5 + 3.5, independently */
	addg2	$0g3.5,r4
	cmpg	r0,r4
	jneq	fail

	/* ---- H_floating two-operand arithmetic ---- */

	/* 6: subh2  2.0 -= 0.5 == 1.5 */
	movl	$6,r11
	movh	$0h2.0,r0
	subh2	$0h0.5,r0
	cmph	r0,$0h1.5
	jneq	fail

	/* 7: mulh2  2.0 *= 0.5 == 1.0 */
	movl	$7,r11
	movh	$0h2.0,r0
	mulh2	$0h0.5,r0
	cmph	r0,$0h1.0
	jneq	fail

	/* 8: divh2  3.0 /= 2.0 == 1.5 */
	movl	$8,r11
	movh	$0h3.0,r0
	divh2	$0h2.0,r0
	cmph	r0,$0h1.5
	jneq	fail

	/* 9: acbh, the same loop in H */
	movl	$9,r11
	clrl	r10
	movh	$0h0.5,r0
	subh2	$0h0.5,r0		/* index = 0.0 */
2:	incl	r10
	acbh	$0h3.0,$0h1.0,r0,2b
	cmpl	r10,$4
	jneq	fail
	cmph	r0,$0h4.0
	jneq	fail

	/* 10: emodh  1.5 * 4.0 == 6.0 exactly */
	movl	$10,r11
	emodh	$0h1.5,$0,$0h4.0,eint,hfrac
	cmpl	eint,$6
	jneq	fail
	movh	hfrac,r0
	tsth	r0
	jneq	fail

	/* 11: polyh  2.0*x + 3.0 at x = 2.0 is 7.0 */
	movl	$11,r11
	polyh	$0h2.0,$1,ptblh
	movh	$0h3.5,r6
	addh2	$0h3.5,r6
	cmph	r0,r6
	jneq	fail

	/* ---- the D/F <-> H converts ---- */

	/* 12: cvtfh  F 1.5 -> H 1.5 */
	movl	$12,r11
	cvtfh	$0f1.5,r0
	cmph	r0,$0h1.5
	jneq	fail

	/* 13: cvthf  H 1.5 -> F 1.5 */
	movl	$13,r11
	cvthf	$0h1.5,r0
	cmpf	r0,$0f1.5
	jneq	fail

	/* 14: cvtdh  D 1.5 -> H 1.5 */
	movl	$14,r11
	cvtdh	$0f1.5,r0
	cmph	r0,$0h1.5
	jneq	fail

	/* 15: cvthd  H 1.5 -> D 1.5 */
	movl	$15,r11
	cvthd	$0h1.5,r0
	cmpd	r0,$0f1.5
	jneq	fail

	/* 16: F -> H -> F round trip on a value with a real fraction.  1.0/3.0
	 * has no exact representation, so a widening convert that dropped or
	 * misplaced fraction bits could not survive the trip back. */
	movl	$16,r11
	divf3	$0f3.0,$0f1.0,r10	/* r10 = 1.0/3.0 in F */
	cvtfh	r10,r0
	cvthf	r0,r4
	cmpf	r4,r10
	jneq	fail

	/* ---- the octaword address forms ---- */

	/* 17: movah computes the address, it does not read the operand */
	movl	$17,r11
	movah	hbuf,r0
	movab	hbuf,r4
	cmpl	r0,r4
	jneq	fail

	/* 18: pushah pushes that same address */
	movl	$18,r11
	pushah	hbuf
	movl	(sp)+,r0
	cmpl	r0,r4
	jneq	fail

	movl	$3,al			/* write(1,"ok\n",3) */
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	r11,r0
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0
eint:	.long	0
efrac:	.long	0,0
hfrac:	.long	0,0,0,0
ptblg:	.long	0,0,0,0
ptblh:	.long	0,0,0,0,0,0,0,0
hbuf:	.long	0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
