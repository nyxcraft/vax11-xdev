/* F_floating and D_floating instruction probe.
 *
 * Self-checking exerciser for apsim's single- and double-precision VAX float
 * ops.  Checks are VALUE-level: results are compared with cmpf/cmpd against
 * known float short literals, or via algebraic identities (a+b==b+a, a*2==a+a,
 * (a-b)+b==a, div/mul inverse) and integer round-trips through the cvt* ops.
 * This keeps the expected values independent of the raw VAX bit layout.
 *
 * Register use: r11 holds the current test id (exit status on failure); D
 * values live in register PAIRS (r2:r3, r4:r5).  Branches to fail use jump
 * forms (b-forms would be "Branch too far").  Prints exactly "ok" on success;
 * on failure exits with the failing test id.
 *
 * cmpf/cmpd a,b: N=1 if a<b, Z=1 if a==b (V=C=0).  tstf/tstd: N,Z from value.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ---- F_floating ---- */

	/* 1: movf identity */
	movl	$1,r11
	movf	$0f1.5,r0
	cmpf	r0,$0f1.5
	jneq	fail

	/* 2: mnegf twice restores value */
	movl	$2,r11
	mnegf	$0f2.0,r0
	mnegf	r0,r1
	cmpf	r1,$0f2.0
	jneq	fail

	/* 3: mnegf produces a value < the positive (N set) */
	movl	$3,r11
	mnegf	$0f1.0,r0
	cmpf	r0,$0f1.0
	jgeq	fail

	/* 4: addf2  0.5 += 0.5 == 1.0 */
	movl	$4,r11
	movf	$0f0.5,r0
	addf2	$0f0.5,r0
	cmpf	r0,$0f1.0
	jneq	fail

	/* 5: addf3  0.5 + 0.5 == 1.0 */
	movl	$5,r11
	addf3	$0f0.5,$0f0.5,r0
	cmpf	r0,$0f1.0
	jneq	fail

	/* 6: addf commutative  0.5+1.0 == 1.0+0.5 */
	movl	$6,r11
	addf3	$0f0.5,$0f1.0,r0
	addf3	$0f1.0,$0f0.5,r1
	cmpf	r0,r1
	jneq	fail

	/* 7: subf2  2.0 -= 0.5 == 1.5 */
	movl	$7,r11
	movf	$0f2.0,r0
	subf2	$0f0.5,r0
	cmpf	r0,$0f1.5
	jneq	fail

	/* 8: subf3  2.0 - 0.5 == 1.5  (dst = src2 - src1) */
	movl	$8,r11
	subf3	$0f0.5,$0f2.0,r0
	cmpf	r0,$0f1.5
	jneq	fail

	/* 9: subf identity  (2.0-0.5)+0.5 == 2.0 */
	movl	$9,r11
	subf3	$0f0.5,$0f2.0,r0
	addf2	$0f0.5,r0
	cmpf	r0,$0f2.0
	jneq	fail

	/* 10: mulf2  1.5 *= 2.0 == 3.0 */
	movl	$10,r11
	movf	$0f1.5,r0
	mulf2	$0f2.0,r0
	cmpf	r0,$0f3.0
	jneq	fail

	/* 11: mulf3  2.0 * 1.5 == 3.0 */
	movl	$11,r11
	mulf3	$0f2.0,$0f1.5,r0
	cmpf	r0,$0f3.0
	jneq	fail

	/* 12: a*2 == a+a  (1.5*2 == 1.5+1.5) */
	movl	$12,r11
	mulf3	$0f2.0,$0f1.5,r0
	addf3	$0f1.5,$0f1.5,r1
	cmpf	r0,r1
	jneq	fail

	/* 13: divf2  3.0 /= 2.0 == 1.5 */
	movl	$13,r11
	movf	$0f3.0,r0
	divf2	$0f2.0,r0
	cmpf	r0,$0f1.5
	jneq	fail

	/* 14: divf3  3.0 / 2.0 == 1.5  (dst = src2 / src1) */
	movl	$14,r11
	divf3	$0f2.0,$0f3.0,r0
	cmpf	r0,$0f1.5
	jneq	fail

	/* 15: div/mul inverse  (3.0/2.0)*2.0 == 3.0 */
	movl	$15,r11
	divf3	$0f2.0,$0f3.0,r0
	mulf2	$0f2.0,r0
	cmpf	r0,$0f3.0
	jneq	fail

	/* 16: cmpf less  1.0 < 2.0 -> N=1 */
	movl	$16,r11
	cmpf	$0f1.0,$0f2.0
	jgeq	fail

	/* 17: cmpf greater  2.0 > 1.0 -> N=0,Z=0 */
	movl	$17,r11
	cmpf	$0f2.0,$0f1.0
	jleq	fail

	/* 18: cmpf equal */
	movl	$18,r11
	cmpf	$0f1.5,$0f1.5
	jneq	fail

	/* 19: tstf positive -> N=0,Z=0 */
	movl	$19,r11
	tstf	$0f0.5
	jleq	fail

	/* 20: tstf negative -> N=1 */
	movl	$20,r11
	mnegf	$0f0.5,r0
	tstf	r0
	jgeq	fail

	/* 21: tstf zero -> Z=1  (0.5-0.5) */
	movl	$21,r11
	subf3	$0f0.5,$0f0.5,r0
	tstf	r0
	jneq	fail

	/* ---- D_floating (register pairs) ---- */

	/* 22: movd identity */
	movl	$22,r11
	movd	$0f1.5,r2
	cmpd	r2,$0f1.5
	jneq	fail

	/* 23: mnegd twice restores value */
	movl	$23,r11
	mnegd	$0f2.0,r2
	mnegd	r2,r4
	cmpd	r4,$0f2.0
	jneq	fail

	/* 24: addd2  0.5 += 0.5 == 1.0 */
	movl	$24,r11
	movd	$0f0.5,r2
	addd2	$0f0.5,r2
	cmpd	r2,$0f1.0
	jneq	fail

	/* 25: addd3  0.5 + 0.5 == 1.0 */
	movl	$25,r11
	addd3	$0f0.5,$0f0.5,r2
	cmpd	r2,$0f1.0
	jneq	fail

	/* 26: addd commutative  0.5+1.0 == 1.0+0.5 */
	movl	$26,r11
	addd3	$0f0.5,$0f1.0,r2
	addd3	$0f1.0,$0f0.5,r4
	cmpd	r2,r4
	jneq	fail

	/* 27: subd3  2.0 - 0.5 == 1.5 */
	movl	$27,r11
	subd3	$0f0.5,$0f2.0,r2
	cmpd	r2,$0f1.5
	jneq	fail

	/* 28: muld3  2.0 * 1.5 == 3.0 */
	movl	$28,r11
	muld3	$0f2.0,$0f1.5,r2
	cmpd	r2,$0f3.0
	jneq	fail

	/* 29: divd3  3.0 / 2.0 == 1.5 */
	movl	$29,r11
	divd3	$0f2.0,$0f3.0,r2
	cmpd	r2,$0f1.5
	jneq	fail

	/* 30: cmpd less  1.0 < 2.0 -> N=1 */
	movl	$30,r11
	cmpd	$0f1.0,$0f2.0
	jgeq	fail

	/* 31: tstd zero -> Z=1 */
	movl	$31,r11
	subd3	$0f0.5,$0f0.5,r2
	tstd	r2
	jneq	fail

	/* 32: tstd positive -> N=0,Z=0 */
	movl	$32,r11
	tstd	$0f1.5
	jleq	fail

	/* ---- converts ---- */

	/* 33: cvtfl  F 2.0 -> long 2 (truncates) */
	movl	$33,r11
	cvtfl	$0f2.0,r0
	cmpl	r0,$2
	jneq	fail

	/* 34: cvtlf  long 2 -> F 2.0 */
	movl	$34,r11
	cvtlf	$2,r0
	cmpf	r0,$0f2.0
	jneq	fail

	/* 35: cvtfl/cvtlf integer round-trip  5 */
	movl	$35,r11
	cvtlf	$5,r0
	cvtfl	r0,r1
	cmpl	r1,$5
	jneq	fail

	/* 36: cvtfl truncates 1.5 -> 1 */
	movl	$36,r11
	cvtfl	$0f1.5,r0
	cmpl	r0,$1
	jneq	fail

	/* 37: cvtrfl rounds 1.5 -> 2 */
	movl	$37,r11
	cvtrfl	$0f1.5,r0
	cmpl	r0,$2
	jneq	fail

	/* 38: cvtfd  F 1.5 -> D 1.5 (exact widening) */
	movl	$38,r11
	cvtfd	$0f1.5,r2
	cmpd	r2,$0f1.5
	jneq	fail

	/* 39: cvtdf  D 1.5 -> F 1.5 */
	movl	$39,r11
	movd	$0f1.5,r2
	cvtdf	r2,r0
	cmpf	r0,$0f1.5
	jneq	fail

	/* 40: cvtfd/cvtdf round-trip  2.0 */
	movl	$40,r11
	cvtfd	$0f2.0,r2
	cvtdf	r2,r0
	cmpf	r0,$0f2.0
	jneq	fail

	/* 41: cvtld  long 3 -> D 3.0 */
	movl	$41,r11
	cvtld	$3,r2
	cmpd	r2,$0f3.0
	jneq	fail

	/* 42: cvtld/cvtdl integer round-trip  3 */
	movl	$42,r11
	cvtld	$3,r2
	cvtdl	r2,r0
	cmpl	r0,$3
	jneq	fail

	/* 43: cvtfw  F 2.0 -> word 2 */
	movl	$43,r11
	clrl	r0
	cvtfw	$0f2.0,r0
	cmpl	r0,$2
	jneq	fail

	/* 44: cvtwf  word 2 -> F 2.0 */
	movl	$44,r11
	cvtwf	$2,r0
	cmpf	r0,$0f2.0
	jneq	fail

	/* 45: cvtwf/cvtfw integer round-trip  7 */
	movl	$45,r11
	clrl	r1
	cvtwf	$7,r0
	cvtfw	r0,r1
	cmpl	r1,$7
	jneq	fail

	/* write(1,"ok\n",3), exit(0) */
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
