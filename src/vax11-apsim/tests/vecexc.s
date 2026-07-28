/* Vector arithmetic exceptions: recorded, then reported at the NEXT vector
 * instruction.
 *
 * A vector processor runs ahead of the scalar one, so it cannot fault the
 * instruction that issued an operation -- by the time an element divides by
 * zero, the scalar processor is somewhere else entirely.  The architecture
 * (VAX MACRO and Instruction Set Reference, ch.10) therefore separates the two:
 *
 *   the exception is RECORDED in the Vector Arithmetic Exception Register and
 *   a default result is written into the destination element, and the vector
 *   processor DISABLES itself (VPSR<AEX> set, VPSR<VEN> cleared, 10.6.3);
 *
 *   the next vector instruction the scalar processor issues -- any of them,
 *   MFVP and MTVP included -- then takes a vector-processor-disabled FAULT,
 *   and that is where software finds out.
 *
 * VAER and VPSR are internal processor registers reached with MFPR/MTPR, which
 * is privileged, so a user-mode program never reads them: the KERNEL fields the
 * fault and reports to the process.  apsim is the kernel, so the fault surfaces
 * as SIGFPE with the si_code the recorded condition implies.  That is why the
 * checks below observe the SIGNAL and the ELEMENT, never a register.
 *
 *   1  a divide by zero does NOT fault the instruction that issued it
 *   2  it writes the architected default result: a reserved operand carrying
 *      the exception type, sign<15>=1, exponent 0, ETYPE<3:0> = 2 for divide
 *      by zero (Figure 10.13, Table 10.16) -- so the element says WHY, and any
 *      ordinary floating instruction that reads it still faults
 *   3  the NEXT vector instruction takes the fault: SIGFPE, si_code FPE_FLTDIV
 *   4  it is a FAULT, not a trap -- the instruction is re-executed after the
 *      handler returns, so it does its work
 *   5  once reported, the condition is cleared and the vector unit runs again
 *   6  floating underflow is suppressed by default: control word <13> EXC
 *      clear leaves a zero result and records nothing (10.13.1)
 *   7  with EXC set the same underflow reports, si_code FPE_FLTUND, and the
 *      element carries ETYPE = 1
 *   8  floating overflow is always enabled, EXC or not, and carries ETYPE = 8
 *   9  integer overflow is EXC-gated like underflow, and reports FPE_INTOVF
 *  10  a reserved-operand SOURCE reports FPE_FLTINV with ETYPE = 4
 *
 * Control word: <15>MOE <14>MTF <13>EXC <11:8>Va <7:4>Vb <3:0>Vc.
 * ETYPE bits: <0> underflow, <1> divide by zero, <2> reserved operand,
 * <3> overflow -- the same four as the low bits of the VAER condition summary.
 *
 * Delivery uses the synthetic 4.2 path -- handler(sig, code, scp) -- which is
 * what apsim gives a sigaction with no vers-3 trampoline.  NetBSD SIGFPE=8;
 * FPE_INTOVF=2, FPE_FLTDIV=3, FPE_FLTOVF=4, FPE_FLTUND=5, FPE_FLTINV=7.
 * r11 holds the check id; on failure it becomes the exit code.  Prints exactly
 * "ok".  Requires VAX11_UNIVERSE=netbsd.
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

	movf	$0f1.0,fa
	movf	$0f2.0,fa+4
	movf	$0f3.0,fa+8
	movf	$0f4.0,fa+12
	clrl	fz			/* all +0.0 */
	clrl	fz+4
	clrl	fz+8
	clrl	fz+12
	movl	$0x00008004,rop		/* a reserved operand, ETYPE 4 */
	movl	$0x00008004,rop+4
	movl	$0x00008004,rop+8
	movl	$0x00008004,rop+12
	movl	$0x7fffffff,ia
	movl	$0x7fffffff,ia+4
	movl	$0x7fffffff,ia+8
	movl	$0x7fffffff,ia+12
	movf	tiny,ua			/* 2^-80: its square underflows F */
	movf	tiny,ua+4
	movf	tiny,ua+8
	movf	tiny,ua+12
	movf	huge,oa			/* 2^126: its square overflows F */
	movf	huge,oa+4
	movf	huge,oa+8
	movf	huge,oa+12

	vldl	$0x1,fa,$4		/* V1 = {1.0,2.0,3.0,4.0} */
	vldl	$0x2,fz,$4		/* V2 = all +0.0 */

	/* --- 1: the issuing instruction does not fault --- */
	movl	$1,r11
	clrl	caught
	vvdivf	$0x123			/* V3 = V1 / 0 */
	tstl	caught
	jneq	fail

	/* --- 2 and 3: the next vector instruction takes the fault, and only
	 * then.  vstl is that instruction; it is a FAULT, so after the handler
	 * returns it re-executes and stores for real -- which is how check 2
	 * gets to look at the element at all. --- */
	movl	$3,r11
	vstl	$0x3,fr,$4
	tstl	caught
	jeql	fail
	cmpl	signo,$8
	jneq	fail
	cmpl	code,$3			/* FPE_FLTDIV */
	jneq	fail

	movl	$2,r11
	cmpl	fr,$0x00008002		/* reserved operand, ETYPE = divide by zero */
	jneq	fail

	/* --- 4: the faulting instruction really did run (check 2 read what it
	 * stored), and --- 5: the condition is cleared, so the unit runs on --- */
	movl	$5,r11
	clrl	caught
	vldl	$0x1,fa,$4
	vvaddf	$0x113
	vstl	$0x3,fr,$4
	tstl	caught
	jneq	fail			/* no lingering report */

	/* --- 6: underflow with EXC clear: zero, nothing recorded --- */
	movl	$6,r11
	clrl	caught
	vldl	$0x1,ua,$4
	vvmulf	$0x113			/* V3 = V1 * V1, underflows */
	vstl	$0x3,fr,$4
	tstl	caught
	jneq	fail
	tstl	fr
	jneq	fail			/* a clean zero */

	/* --- 7: with EXC set it reports, and the element carries ETYPE 1 --- */
	movl	$7,r11
	clrl	caught
	vvmulf	$0x2113			/* 0x2000 = EXC */
	vstl	$0x3,fr,$4
	tstl	caught
	jeql	fail
	cmpl	code,$5			/* FPE_FLTUND */
	jneq	fail
	cmpl	fr,$0x00008001		/* ETYPE = underflow */
	jneq	fail

	/* --- 8: overflow is always enabled -- no EXC in this control word --- */
	movl	$8,r11
	clrl	caught
	vldl	$0x1,oa,$4
	vvmulf	$0x113			/* V3 = V1 * V1, overflows */
	vstl	$0x3,fr,$4
	tstl	caught
	jeql	fail
	cmpl	code,$4			/* FPE_FLTOVF */
	jneq	fail
	cmpl	fr,$0x00008008		/* ETYPE = overflow */
	jneq	fail

	/* --- 9: integer overflow, EXC-gated like underflow --- */
	movl	$9,r11
	clrl	caught
	vldl	$0x1,ia,$4
	vvaddl	$0x113			/* no EXC: silent */
	vstl	$0x3,fr,$4
	tstl	caught
	jneq	fail
	clrl	caught
	vvaddl	$0x2113			/* with EXC */
	vstl	$0x3,fr,$4
	tstl	caught
	jeql	fail
	cmpl	code,$2			/* FPE_INTOVF */
	jneq	fail
	cmpl	fr,$0xfffffffe		/* the low 32 bits of the true result */
	jneq	fail

	/* --- 10: a reserved-operand source --- */
	movl	$10,r11
	clrl	caught
	vldl	$0x1,rop,$4
	vldl	$0x2,fa,$4
	vvaddf	$0x123
	vstl	$0x3,fr,$4
	tstl	caught
	jeql	fail
	cmpl	code,$7			/* FPE_FLTINV */
	jneq	fail
	cmpl	fr,$0x00008004		/* ETYPE = reserved operand */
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

	/* handler(signo, code, scp).  The disabled fault leaves the PC ON the
	 * vector instruction, and apsim has already re-enabled the vector unit,
	 * so returning normally re-executes it -- which is the point. */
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
oa:	.long	0,0,0,0
ia:	.long	0,0,0,0
	/* F_floating with frac 0 is 2^(exp-129).  exp 0x31 = 2^-80, whose square
	 * needs exp -31; exp 0xff = 2^126, whose square needs exp 384. */
tiny:	.word	0x1880,0
huge:	.word	0x7f80,0
okmsg:	.byte	111,107,10
	.byte	0
