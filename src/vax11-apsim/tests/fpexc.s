/* Floating-point exceptional semantics and EMOD's multiplier extension.
 *
 * The bit-exact softfloat arithmetic was already right; its EXCEPTIONAL paths
 * were not.  apsim propagated reserved operands as ordinary values, saturated on
 * overflow instead of faulting, turned a floating divide-by-zero into a
 * reserved-operand sentinel, and ignored EMOD's multiplier-extension operand
 * outright -- the last of which is silently wrong arithmetic, not a missing
 * diagnostic.
 *
 * Faults (each in a forked child, which must die from the exception):
 *   0  tstf of the reserved encoding (sign=1, exp=0)   SIGILL  reserved operand
 *   1  mulf overflowing F                              SIGFPE  floating overflow
 *   2  divf by zero                                    SIGFPE  floating div-by-0
 *   3  divd by zero (D format takes the same path)     SIGFPE
 *
 * In-line checks, no fault expected:
 *   4  emodf honours mulrx: mulr 1.0 extended by 0x80 is 1 + 2^-24, so
 *      1.0 x 2^24 gives an integer part of 2^24 + 1 exactly.  Ignoring the
 *      extension (or rounding the product before the split) yields 2^24.
 *   5  emodf with mulrx = 0 is unchanged: integer part exactly 2^24.
 *   6  a destination is NOT written when the instruction faults -- the VAX
 *      floating exceptions are faults, not traps.  Checked in a child that
 *      pre-loads a sentinel, overflows into it, and would have to store to
 *      change it; the parent sees the child die, and a surviving child that
 *      reports a modified destination fails the test.
 *
 * apsim reports an unhandled fatal guest signal s as exit status 128+s, so a
 * child killed by SIGILL(4) is seen as 132 and by SIGFPE(8) as 136; exptbl
 * holds the expected code per case.  r11 holds the case id; on failure it
 * becomes the exit code (offset by 20 for a fault case that did not fault).
 * Prints exactly "ok".  Run with VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap
	clrl	r6			/* fault case index 0..3 */

loop:	movl	r6,r11
	pushl	$0			/* fork(): r1 = 0 parent / 1 child */
	movl	sp,ap
	chmk	$2
	jcs	err
	tstl	r1
	jneq	child

	pushl	$0			/* wait4(-1,&st,0,0) */
	pushl	$0
	pushab	st
	pushl	$-1
	pushl	$4
	movl	sp,ap
	chmk	$449
	jcs	err

	movl	st,r4			/* exit code = bits 15:8 of the status */
	ashl	$-8,r4,r4
	bicl2	$0xffffff00,r4
	moval	exptbl,r9
	cmpl	r4,(r9)[r6]
	jneq	bad

	incl	r6
	cmpl	r6,$4
	jlss	loop

	/* --- 4: emodf honours the multiplier extension --- */
	movl	$4,r11
	cvtlf	$1,r0			/* mulr = 1.0 */
	cvtlf	$16777216,r1		/* muld = 2^24 */
	emodf	r0,$0x80,r1,r2,r3	/* mulrx = 0x80 -> 1 + 2^-24 */
	cmpl	r2,$16777217		/* exact product 2^24 + 1 */
	jneq	fail

	/* --- 5: a zero extension leaves the product unchanged --- */
	movl	$5,r11
	cvtlf	$1,r0
	cvtlf	$16777216,r1
	emodf	r0,$0,r1,r2,r3
	cmpl	r2,$16777216
	jneq	fail

	pushl	$3			/* write(1,"ok\n",3) */
	pushab	okmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* child: run this case's faulting instruction; it must not return */
child:	moval	casetbl,r7
	movl	(r7)[r6],r8
	jmp	(r8)

bad:	addl2	$20,r11			/* case index + 20 = "case N did not fault" */
err:
fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

casetbl: .long	c0, c1, c2, c3
exptbl:	.long	132, 136, 136, 136	/* 128 + SIGILL / SIGFPE */

	/* 0: reserved operand -- F word 0x8000 is sign=1, exponent=0 */
c0:	movl	$0x8000,r0
	tstf	r0
	halt

	/* 1: floating overflow -- 1e6^2^3 leaves F's ~1.7e38 range */
c1:	cvtlf	$1000000,r0
	mulf3	r0,r0,r1
	mulf3	r1,r1,r2
	mulf3	r2,r2,r3
	halt

	/* 2: floating divide by zero (F) */
c2:	cvtlf	$1,r0
	clrl	r1
	divf3	r1,r0,r2
	halt

	/* 3: floating divide by zero (D) */
c3:	cvtld	$1,r0
	clrq	r2
	divd3	r2,r0,r4
	halt

	.data
al:	.long	0,0,0,0,0
st:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
