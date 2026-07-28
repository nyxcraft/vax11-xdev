/* Condition-code + operand-signature conformance probe.
 *
 * The interpreter's normal data paths were solid, but a batch of instructions
 * set NZVC wrongly (or a shared operand-signature table mis-declared an
 * operand).  Every expected value here is derived from the DEC VAX Architecture
 * Reference Manual, not from apsim's output, and each check is written so it
 * FAILS on the pre-fix behaviour:
 *
 *   1-2  integer CVT must clear C           (was: C left unchanged)
 *   3-4  ROTL must preserve C               (was: C cleared)
 *   5-8  floating MOVF/D/G/H must preserve C (was: C cleared by the FP setcc)
 *   9-10 CMPC3 sets N signed / C unsigned    (was: C always 0, N from unsigned)
 *   11   LOCC sets N<-0,V<-0,C<-0            (was: only Z touched)
 *   12   SOBGEQ sets N/Z/V, preserves C      (was: no CC update)
 *   13   ACBL sets V on integer overflow     (was: V always 0)
 *   14   DIVB2 type_min/-1 sets V            (was: only 32-bit INT_MIN caught)
 *   15   RET restores NZVC from the frame PSW (was: callee's codes leaked out)
 *   16   CVTBF dest is F_floating: (r1)+ strides by 4 (was: byte, strode by 1)
 *   17   DIVD3 (write quotient) still divides correctly
 *
 * The C-preserve checks seed a known carry with "cmpl $3,$5" (3 <u 5 -> C=1)
 * or "cmpl $5,$3" (C=0); the C-clear checks confirm a seeded C=1 is gone.
 * r11 holds the running test id; on failure it becomes the exit code.  Prints
 * exactly "ok".  Run under any personality (VAX11_UNIVERSE unset is fine).
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* 1: cvtbl clears C (sign-extend, no overflow) */
	movl	$1,r11
	cmpl	$3,$5			/* C=1 */
	cvtbl	$5,r0
	jcs	fail			/* CVT must clear C */

	/* 2: cvtwb clears C (truncating convert, fits -> V=0) */
	movl	$2,r11
	cmpl	$3,$5			/* C=1 */
	cvtwb	$5,r0
	jcs	fail

	/* 3: rotl preserves C (C=1 kept) */
	movl	$3,r11
	cmpl	$3,$5			/* C=1 */
	rotl	$4,$1,r0		/* r0 = 16 */
	jcc	fail			/* ROTL must NOT clear C */

	/* 4: rotl preserves C (C=0 kept) */
	movl	$4,r11
	cmpl	$5,$3			/* C=0 */
	rotl	$4,$1,r0
	jcs	fail

	/* 5: movf preserves C */
	movl	$5,r11
	movl	$0x4080,r1		/* F 1.0 bit pattern (normal, not reserved) */
	cmpl	$3,$5			/* C=1 */
	movf	r1,r0
	jcc	fail

	/* 6: movd preserves C */
	movl	$6,r11
	movl	$0x4080,r2
	clrl	r3
	cmpl	$3,$5			/* C=1 */
	movd	r2,r0
	jcc	fail

	/* 7: movg preserves C */
	movl	$7,r11
	movl	$0x4080,r2
	clrl	r3
	cmpl	$3,$5			/* C=1 */
	movg	r2,r0
	jcc	fail

	/* 8: movh preserves C */
	movl	$8,r11
	movl	$0x4080,r2
	clrl	r3
	clrl	r4
	clrl	r5
	cmpl	$3,$5			/* C=1 */
	movh	r2,r0
	jcc	fail

	/* 9: cmpc3 0x00 vs 0x80 -> N=0 (signed 0 not< -128), C=1 (unsigned 0<128) */
	movl	$9,r11
	cmpc3	$1,b00,b80
	jcc	fail			/* C must be 1 */
	jlss	fail			/* N must be 0 */
	jeql	fail			/* Z must be 0 (bytes differ) */

	/* 10: cmpc3 0x80 vs 0x00 -> N=1 (signed -128<0), C=0 (unsigned 128 not<0) */
	movl	$10,r11
	cmpc3	$1,b80,b00
	jcs	fail			/* C must be 0 */
	jgeq	fail			/* N must be 1 */

	/* 11: locc that finds the char clears N/V/C, leaves Z=0 */
	movl	$11,r11
	bispsw	$0xf			/* dirty: N=Z=V=C=1 */
	locc	$0x41,$4,sbuf		/* 'A' at offset 0 -> found, R0=4 */
	jlss	fail			/* N must be 0 */
	jvs	fail			/* V must be 0 */
	jcs	fail			/* C must be 0 */
	jeql	fail			/* Z must be 0 (R0 != 0) */

	/* 12: sobgeq decrements to 0 -> Z=1, N=0, V=0, C preserved */
	movl	$12,r11
	movl	$1,r1
	cmpl	$3,$5			/* C=1 */
	sobgeq	r1,1f
1:	jcc	fail			/* C preserved */
	jneq	fail			/* Z=1 (result hit 0) */
	tstl	r1
	jneq	fail			/* r1 really 0 */

	/* 13: acbl INT_MAX + 1 -> overflow, V=1, N=1 */
	movl	$13,r11
	movl	$0x7fffffff,r1
	bicpsw	$0xf			/* clear CC */
	acbl	$0,$1,r1,2f
2:	jvc	fail			/* V must be 1 */
	jgeq	fail			/* N must be 1 (result is INT_MIN) */

	/* 14: divb2 -128 / -1 = 128 overflows a byte -> V=1 (type-aware) */
	movl	$14,r11
	movl	$0x80,r1		/* low byte = -128 */
	bicpsw	$0xf			/* clear CC */
	divb2	$-1,r1
	jvc	fail			/* V must be 1 */

	/* 15: RET restores NZVC from the frame PSW (do_call wrote them 0) */
	movl	$15,r11
	calls	$0,sub			/* callee sets N=Z=V=C=1, then rets */
	jlss	fail			/* N must be 0 after RET */
	jvs	fail			/* V must be 0 */
	jcs	fail			/* C must be 0 */
	jeql	fail			/* Z must be 0 */

	/* 16: cvtbf's F_floating destination strides (r1)+ by 4, not 1 */
	movl	$16,r11
	movab	fbuf,r1
	movl	r1,r2			/* save base */
	cvtbf	$2,(r1)+
	subl2	r2,r1			/* r1 = post-increment delta */
	cmpl	r1,$4
	jneq	fail

	/* 17: divd3 (write quotient) still computes 6.0 / 2.0 = 3.0 */
	movl	$17,r11
	cvtld	$6,dsix
	cvtld	$2,dtwo
	divd3	dtwo,dsix,dquo		/* dquo = dsix / dtwo */
	cvtdl	dquo,r0
	cmpl	r0,$3
	jneq	fail

	/* 18: float->integer convert sets V when the value does not fit.
	 * CVTFB of 128.0 stores the low byte (0x80) and MUST set V -- 128 is out
	 * of range for a signed byte.  apsim used to clear V unconditionally, so
	 * an overflowing conversion was indistinguishable from an exact one. */
	movl	$18,r11
	cvtlf	$128,r0			/* r0 = 128.0 (F) */
	bicpsw	$0xf			/* clear CC */
	cvtfb	r0,r1
	jvc	fail			/* V must be 1 */
	cmpb	r1,$0x80		/* low-order bits stored */
	jneq	fail

	/* 19: an IN-RANGE convert still clears V (the flag is not sticky) */
	movl	$19,r11
	cvtlf	$5,r0			/* r0 = 5.0 (F) */
	bispsw	$2			/* dirty: set V */
	cvtfb	r0,r1
	jvs	fail			/* V must be cleared */
	cmpb	r1,$5
	jneq	fail

	/* 20: CVTFL overflow -- 2^32 exceeds a signed longword, so V is set.
	 * The value is built by squaring 65536.0 rather than hand-encoding F bits,
	 * so the check does not depend on the float layout. */
	movl	$20,r11
	cvtlf	$65536,r0		/* 65536.0 */
	mulf3	r0,r0,r1		/* r1 = 2^32, past the longword range */
	bicpsw	$0xf			/* clear CC */
	cvtfl	r1,r2
	jvc	fail			/* V must be 1 (magnitude exceeds a longword) */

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

	/* callee for test 15: dirty every condition code, then return */
sub:	.word	0
	bispsw	$0xf
	ret

	.data
al:	.long	0,0,0,0,0
b00:	.byte	0,0,0,0
b80:	.byte	0x80,0,0,0
sbuf:	.byte	0x41,0,0,0
fbuf:	.long	0,0
dsix:	.long	0,0
dtwo:	.long	0,0
dquo:	.long	0,0
okmsg:	.byte	111,107,10
	.byte	0
