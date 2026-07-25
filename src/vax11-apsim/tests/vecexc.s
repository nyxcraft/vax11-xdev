/* Vector arithmetic exceptions: recorded now, reported at a synchronization
 * point.
 *
 * A vector processor runs ahead of the scalar one, so it cannot fault the
 * instruction that issued an operation -- by the time an element divides by
 * zero, the scalar processor is somewhere else entirely.  The architecture
 * therefore splits the two halves: the exception is RECORDED in vector state,
 * and the program is told at a synchronization point.  apsim used to do
 * neither, and the divide by zero was visible only as a poisoned element.
 *
 *   1  a vector divide by zero records VECS = divide-by-zero and sets the VDRM
 *      bit for the DESTINATION register, and the element still holds the
 *      reserved-operand pattern
 *   2  VDRM accumulates: a second failing operation into a different register
 *      leaves both bits set, so one read names every register to distrust
 *   3  a reserved-operand source outranks a divide by zero -- the condition
 *      kept is the highest-priority one, not the last one seen
 *   4  VSYNC reports it: SIGFPE, with si_code naming the condition
 *   5  VAER is STICKY -- the handler can read it, and a second VSYNC without
 *      acknowledging reports again
 *   6  writing VDRM (MTVP 4) acknowledges: VSYNC is then silent
 *   7  floating underflow is enable-gated by control word bit 13 (EXC), the
 *      way PSW<FU> gates the scalar one: without EXC it flushes to zero and
 *      records nothing
 *   8  with EXC set, the same underflow is recorded
 *   9  integer overflow is gated the same way (PSW<IV>'s counterpart)
 *  10  a clean operation records nothing, and VSYNC over it is silent
 *
 * MTVP/MFVP regnum: 0=VLR 1=VMRlo 2=VMRhi 3=VCR 4=VAER.VDRM 5=VAER.VECS.
 * VECS: 1 divide-by-zero, 2 reserved operand, 4 overflow, 6 underflow,
 * 8 integer overflow.  These numbers are an apsim convention -- the real ones
 * are in a manual figure -- exactly like the MTVP register numbers and the
 * VCMP relation codes this probe already relies on.
 *
 * Control word: <15>MOE <14>MTF <13>EXC <11:8>Va <7:4>Vb <3:0>Vc.
 *
 * Delivery uses the synthetic 4.2 path -- handler(sig, code, scp) -- which is
 * what apsim gives a sigaction with no vers-3 trampoline.  A VSYNC report is a
 * TRAP, so the PC is already past it and the handler returns normally.
 *
 * NetBSD SIGFPE=8, FPE_FLTDIV=3, FPE_FLTINV=7, FPE_FLTUND=5, FPE_INTOVF=2.
 * r11 holds the check id; on failure it becomes the exit code.  Prints exactly
 * "ok".  Requires APSIM_KERNEL=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	movab	fpe,sa			/* sigaction(SIGFPE, &sa, 0, 0, 0) */
	movl	$0,sa+4
	movl	$0,sa+8
	movl	$0,sa+12
	movl	$0,sa+16
	movl	$0,sa+20
	pushl	$0			/* vers != 3 -> synthetic delivery */
	pushl	$0
	pushl	$0
	pushab	sa
	pushl	$8
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail

	mtvp	$0,$4			/* VLR = 4 */
	mtvp	$1,$0			/* VMR = 0 */
	mtvp	$2,$0
	mtvp	$4,$0			/* VAER clear to start */
	mtvp	$5,$0

	movf	$0f1.0,fa
	movf	$0f2.0,fa+4
	movf	$0f3.0,fa+8
	movf	$0f4.0,fa+12
	clrl	fz			/* all +0.0 */
	clrl	fz+4
	clrl	fz+8
	clrl	fz+12
	movl	$0x00008000,rop		/* the VAX reserved-operand encoding */
	movl	$0x00008000,rop+4
	movl	$0x00008000,rop+8
	movl	$0x00008000,rop+12

	vldl	$0x1,fa,$4		/* V1 = {1.0,2.0,3.0,4.0} */
	vldl	$0x2,fz,$4		/* V2 = all +0.0 */

	/* --- 1: a divide by zero records the condition and the register --- */
	movl	$1,r11
	vvdivf	$0x123			/* V3 = V1 / 0 */
	mfvp	$5,r0
	cmpl	r0,$1			/* VECS = floating divide by zero */
	jneq	fail
	mfvp	$4,r0
	cmpl	r0,$8			/* VDRM bit 3 -- the DESTINATION, V3 */
	jneq	fail
	vstl	$0x3,fr,$4
	cmpl	fr,$0x00008000		/* and the element is still poisoned */
	jneq	fail

	/* --- 2: VDRM accumulates across operations --- */
	movl	$2,r11
	vvdivf	$0x124			/* V4 = V1 / 0 as well */
	mfvp	$4,r0
	cmpl	r0,$24			/* bits 3 and 4 */
	jneq	fail

	/* --- 3: a reserved-operand source outranks the divide by zero --- */
	movl	$3,r11
	vldl	$0x5,rop,$4		/* V5 = four reserved operands */
	vvaddf	$0x513			/* V3 = V5 + V1: an invalid source */
	mfvp	$5,r0
	cmpl	r0,$2			/* VECS = reserved operand, not 1 */
	jneq	fail

	/* --- 4: VSYNC reports it --- */
	movl	$4,r11
	clrl	caught
	vsync	$0
	tstl	caught
	jeql	fail
	cmpl	signo,$8		/* SIGFPE */
	jneq	fail
	cmpl	code,$7			/* FPE_FLTINV, from VECS = reserved operand */
	jneq	fail

	/* --- 5: unacknowledged, so a second VSYNC says so again --- */
	movl	$5,r11
	clrl	caught
	vsync	$0
	tstl	caught
	jeql	fail
	mfvp	$5,r0
	cmpl	r0,$2			/* still readable by the handler */
	jneq	fail

	/* --- 6: writing VDRM acknowledges --- */
	movl	$6,r11
	mtvp	$4,$0
	mtvp	$5,$0
	clrl	caught
	vsync	$0
	tstl	caught
	jneq	fail			/* silent now */

	/* --- 7: underflow without EXC records nothing.  tiny*tiny is too small
	 * for F_floating, and flushing it to zero is the correct result when the
	 * exception is not enabled. --- */
	movl	$7,r11
	movf	tiny,ua
	movf	tiny,ua+4
	movf	tiny,ua+8
	movf	tiny,ua+12
	vldl	$0x1,ua,$4		/* V1 = all 2^-80 */
	vvmulf	$0x113			/* V3 = V1 * V1 */
	mfvp	$5,r0
	tstl	r0
	jneq	fail			/* nothing recorded */
	vstl	$0x3,fr,$4
	tstl	fr
	jneq	fail			/* and it did flush to a clean zero */

	/* --- 8: with EXC (control word bit 13) the same underflow is recorded */
	movl	$8,r11
	vvmulf	$0x2113			/* 0x2000 = EXC */
	mfvp	$5,r0
	cmpl	r0,$6			/* VECS = floating underflow */
	jneq	fail
	mfvp	$4,r0
	cmpl	r0,$8			/* V3 again */
	jneq	fail
	clrl	caught
	vsync	$0
	cmpl	code,$5			/* FPE_FLTUND */
	jneq	fail
	mtvp	$4,$0
	mtvp	$5,$0

	/* --- 9: integer overflow is gated the same way --- */
	movl	$9,r11
	movl	$0x7fffffff,ia
	movl	$0x7fffffff,ia+4
	movl	$0x7fffffff,ia+8
	movl	$0x7fffffff,ia+12
	vldl	$0x1,ia,$4
	vvaddl	$0x113			/* no EXC: overflow, but nothing recorded */
	mfvp	$5,r0
	tstl	r0
	jneq	fail
	vvaddl	$0x2113			/* with EXC */
	mfvp	$5,r0
	cmpl	r0,$8			/* VECS = integer overflow */
	jneq	fail
	clrl	caught
	vsync	$0
	cmpl	code,$2			/* FPE_INTOVF */
	jneq	fail
	mtvp	$4,$0
	mtvp	$5,$0

	/* --- 10: an operation that cannot fault records nothing --- */
	movl	$10,r11
	vldl	$0x1,fa,$4		/* V1 = {1.0,2.0,3.0,4.0} again */
	vvaddf	$0x2113			/* EXC set, but nothing goes wrong */
	mfvp	$4,r0
	tstl	r0
	jneq	fail
	mfvp	$5,r0
	tstl	r0
	jneq	fail
	clrl	caught
	vsync	$0
	tstl	caught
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

fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* handler(signo, code, scp).  A VSYNC report is a trap, so the saved PC
	 * is already past the VSYNC and returning normally resumes after it. */
fpe:	.word	0
	movl	$1,caught
	movl	4(ap),signo
	movl	8(ap),code
	ret

	.data
al:	.long	0,0,0,0,0,0
sa:	.long	0,0,0,0,0,0
caught:	.long	0
signo:	.long	0
code:	.long	0
fa:	.long	0,0,0,0
fz:	.long	0,0,0,0
fr:	.long	0,0,0,0
rop:	.long	0,0,0,0
ua:	.long	0,0,0,0
ia:	.long	0,0,0,0
	/* F_floating 2^-80: exp 0x31, fraction 0.  Its square needs exp -31,
	 * below the format's minimum of 1. */
tiny:	.word	0x1880,0
okmsg:	.byte	111,107,10
	.byte	0
