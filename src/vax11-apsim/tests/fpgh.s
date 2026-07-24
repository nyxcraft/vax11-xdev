/* G_floating / H_floating instruction probe (the 0xFD-escape extended FP).
 *
 * Self-checking: every result is verified by an INDEPENDENTLY-correct value
 * compare, a round-trip, or an algebraic identity (a+b==b+a, a*2==a+a,
 * (a-b)+b==a, mneg twice == identity) -- never against whatever apsim printed.
 * Uses vax11-as's native $0g/$0h short-literal syntax, so it exercises the
 * whole as -> apsim path for both operand encodings.  Prints exactly "ok".
 *
 * Register discipline: G results live in the pair r0:r1, H results in the
 * quad r0:r3.  G reference values are parked in r4:r5, H references in r6:r9,
 * so a multi-register value is never clobbered by the value it is compared to.
 * r11 = test id (reported as exit status on failure); r12/ap must not be used.
 *
 * Operand order (verified in apsim_core.c fp_dispatch_gh):
 *   subX3 a,b,c -> c = b - a ;  divX3 a,b,c -> c = b / a ;  add/mul commute.
 *   cmpX a,b sets N when a < b.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ---- G_floating ---- */

	/* 1: movg identity */
	movl	$1,r11
	movg	$0g2.0,r0
	cmpg	r0,$0g2.0
	jneq	fail

	/* 2: addg3  0.5 + 0.5 == 1.0 */
	movl	$2,r11
	addg3	$0g0.5,$0g0.5,r0
	cmpg	r0,$0g1.0
	jneq	fail

	/* 3: addg2  0.5 += 0.5 == 1.0 */
	movl	$3,r11
	movg	$0g0.5,r0
	addg2	$0g0.5,r0
	cmpg	r0,$0g1.0
	jneq	fail

	/* 4: addg commutes  0.5+2.0 == 2.0+0.5 */
	movl	$4,r11
	addg3	$0g0.5,$0g2.0,r4
	addg3	$0g2.0,$0g0.5,r0
	cmpg	r0,r4
	jneq	fail

	/* 5: subg3  2.0 - 0.5 == 1.5  (dst = src2 - src1) */
	movl	$5,r11
	subg3	$0g0.5,$0g2.0,r0
	cmpg	r0,$0g1.5
	jneq	fail

	/* 6: subg round-trip  (4.0-1.5)+1.5 == 4.0 */
	movl	$6,r11
	subg3	$0g1.5,$0g4.0,r0
	addg2	$0g1.5,r0
	cmpg	r0,$0g4.0
	jneq	fail

	/* 7: mulg3  2.0 * 0.5 == 1.0 */
	movl	$7,r11
	mulg3	$0g2.0,$0g0.5,r0
	cmpg	r0,$0g1.0
	jneq	fail

	/* 8: a*2 == a+a  for a=1.5 (== 3.0) */
	movl	$8,r11
	mulg3	$0g2.0,$0g1.5,r4
	addg3	$0g1.5,$0g1.5,r0
	cmpg	r0,r4
	jneq	fail

	/* 9: divg3  1.0 / 2.0 == 0.5  (dst = src2 / src1) */
	movl	$9,r11
	divg3	$0g2.0,$0g1.0,r0
	cmpg	r0,$0g0.5
	jneq	fail

	/* 10: div/mul inverse  (3.0/2.0)*2.0 == 3.0 */
	movl	$10,r11
	divg3	$0g2.0,$0g3.0,r0
	mulg2	$0g2.0,r0
	cmpg	r0,$0g3.0
	jneq	fail

	/* 11: mnegg twice == identity */
	movl	$11,r11
	mnegg	$0g2.0,r0
	mnegg	r0,r0
	cmpg	r0,$0g2.0
	jneq	fail

	/* 12: tstg on a negative sets N */
	movl	$12,r11
	mnegg	$0g1.0,r0
	tstg	r0
	jgeq	fail

	/* 13: tstg on a positive clears N and Z */
	movl	$13,r11
	tstg	$0g2.0
	jlss	fail
	jeql	fail

	/* 14: cmpg 1.0,2.0 sets N (1 < 2) */
	movl	$14,r11
	cmpg	$0g1.0,$0g2.0
	jgeq	fail

	/* 15: cmpg 2.0,1.0 clears N (2 > 1) */
	movl	$15,r11
	cmpg	$0g2.0,$0g1.0
	jlss	fail

	/* 16: cvtgl  G 2.0 -> long 2 */
	movl	$16,r11
	cvtgl	$0g2.0,r0
	cmpl	r0,$2
	jneq	fail

	/* 17: cvtlg  long 2 -> G 2.0 */
	movl	$17,r11
	cvtlg	$2,r0
	cmpg	r0,$0g2.0
	jneq	fail

	/* 18: cvtgf  G 1.5 -> F 1.5 */
	movl	$18,r11
	cvtgf	$0g1.5,r0
	cmpf	r0,$0f1.5
	jneq	fail

	/* 19: cvtfg  F 1.5 -> G 1.5 */
	movl	$19,r11
	cvtfg	$0f1.5,r0
	cmpg	r0,$0g1.5
	jneq	fail

	/* 20: cvtgh  G 1.5 -> H 1.5  (result in r0:r3) */
	movl	$20,r11
	cvtgh	$0g1.5,r0
	cmph	r0,$0h1.5
	jneq	fail

	/* 21: cvthg  H 1.5 -> G 1.5 */
	movl	$21,r11
	cvthg	$0h1.5,r0
	cmpg	r0,$0g1.5
	jneq	fail

	/* ---- H_floating ---- */

	/* 22: movh identity */
	movl	$22,r11
	movh	$0h2.0,r0
	cmph	r0,$0h2.0
	jneq	fail

	/* 23: addh3  0.5 + 0.5 == 1.0 */
	movl	$23,r11
	addh3	$0h0.5,$0h0.5,r0
	cmph	r0,$0h1.0
	jneq	fail

	/* 24: addh2  0.5 += 0.5 == 1.0 */
	movl	$24,r11
	movh	$0h0.5,r0
	addh2	$0h0.5,r0
	cmph	r0,$0h1.0
	jneq	fail

	/* 25: addh commutes  0.5+2.0 == 2.0+0.5  (ref in r6:r9) */
	movl	$25,r11
	addh3	$0h0.5,$0h2.0,r6
	addh3	$0h2.0,$0h0.5,r0
	cmph	r0,r6
	jneq	fail

	/* 26: subh3  2.0 - 0.5 == 1.5  (dst = src2 - src1) */
	movl	$26,r11
	subh3	$0h0.5,$0h2.0,r0
	cmph	r0,$0h1.5
	jneq	fail

	/* 27: mulh3  2.0 * 0.5 == 1.0 */
	movl	$27,r11
	mulh3	$0h2.0,$0h0.5,r0
	cmph	r0,$0h1.0
	jneq	fail

	/* 28: a*2 == a+a  for a=1.5 (== 3.0)  (ref in r6:r9) */
	movl	$28,r11
	mulh3	$0h2.0,$0h1.5,r6
	addh3	$0h1.5,$0h1.5,r0
	cmph	r0,r6
	jneq	fail

	/* 29: divh3  1.0 / 2.0 == 0.5  (dst = src2 / src1) */
	movl	$29,r11
	divh3	$0h2.0,$0h1.0,r0
	cmph	r0,$0h0.5
	jneq	fail

	/* 30: mnegh twice == identity */
	movl	$30,r11
	mnegh	$0h2.0,r0
	mnegh	r0,r0
	cmph	r0,$0h2.0
	jneq	fail

	/* 31: tsth on a negative sets N */
	movl	$31,r11
	mnegh	$0h1.0,r0
	tsth	r0
	jgeq	fail

	/* 32: cmph 1.0,2.0 sets N (1 < 2) */
	movl	$32,r11
	cmph	$0h1.0,$0h2.0
	jgeq	fail

	/* 33: cvthl  H 2.0 -> long 2 */
	movl	$33,r11
	cvthl	$0h2.0,r0
	cmpl	r0,$2
	jneq	fail

	/* 34: cvtlh  long 2 -> H 2.0 */
	movl	$34,r11
	cvtlh	$2,r0
	cmph	r0,$0h2.0
	jneq	fail

	/* all checks passed: write(1,"ok\n",3), exit(0) */
	movl	$3,al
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
okmsg:	.byte	111,107,10
	.byte	0
