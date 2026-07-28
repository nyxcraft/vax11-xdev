/* The PSW trap-enable bits: IV, DV, FU and T.
 *
 * apsim modelled only the low four PSW bits, the condition codes.  The other
 * four -- the trap enables -- were accepted by BISPSW and then thrown away, so
 * a program that asked the hardware to trap on overflow did not get the trap,
 * and MOVPSL reported a PSW that was not the one in effect.  They are not an
 * obscure opt-in either: bits 13 and 14 of a procedure's ENTRY MASK are IV and
 * DV, so a compiler turns overflow checking on for a whole procedure with no
 * instruction at all, and RET is what turns it back off in the caller.
 *
 *   1  with IV clear, integer overflow only sets V (the default, unchanged)
 *   2  with IV set, the same overflow raises SIGFPE -- and it is a TRAP, so the
 *      instruction completed first: the truncated sum is in the destination,
 *      and si_code is FPE_INTOVF rather than the generic 1
 *   3  MOVPSL reports the enables, so the PSW can be read back
 *   4  BICPSW clears them again
 *   5  CALLS sets IV from the callee's entry mask bit 13 ...
 *   6  ... and RET restores the caller's, rather than leaking the callee's
 *   7  DV is a separate enable: with IV set but DV clear, decimal overflow
 *      (cvtlp of 1000 into a two-digit packed field) does NOT trap
 *   8  with DV set it does
 *   9  FU governs floating underflow.  With FU clear a tiny NEGATIVE product
 *      flushes to zero and does not trap -- and the zero must be a clean one.
 *      Packing the sign into an otherwise-zero F_floating gives sign=1,exp=0,
 *      which is the VAX RESERVED OPERAND encoding, so a negative underflow
 *      used to leave behind a value that faulted the next instruction to read
 *      it.  This check fails on the stored bits, not on the trap.
 *  10  with FU set, that same underflow raises SIGFPE (a FAULT: the PC is left
 *      on the instruction, so the handler steps over it)
 *  11  T single-steps: setting it makes the SECOND following instruction take
 *      a trace fault, the one-instruction lag that lets the BISPSW itself and
 *      the instruction after it run
 *
 * Delivery uses the synthetic 4.2 path -- handler(sig, code, scp) with the
 * saved PC at scp+20 -- which is what apsim gives a sigaction with no vers-3
 * trampoline.  `resume' non-zero means the handler must move the saved PC
 * there: needed for the FAULTS, where the PC is still on the instruction that
 * faulted and returning normally would re-run it forever.
 *
 * __sigaction_sigtramp=340; NetBSD SIGFPE=8, SIGTRAP=5; struct sigaction is
 * handler@0, mask@4 (16 bytes), flags@20.  r11 holds the check id; on failure
 * it becomes the exit code.  Prints exactly "ok".  Requires VAX11_UNIVERSE=netbsd.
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
	pushl	$0			/* vers: not 3 -> synthetic delivery */
	pushl	$0			/* tramp */
	pushl	$0			/* osa */
	pushab	sa
	pushl	$8
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail

	pushl	$0			/* the same handler for SIGTRAP */
	pushl	$0
	pushl	$0
	pushab	sa
	pushl	$5
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail

	/* --- 1: IV clear (the default): overflow sets V, no signal --- */
	movl	$1,r11
	clrl	caught
	movl	$0x7fffffff,r6
	addl2	$1,r6
	jvc	fail			/* V is set with or without the enable */
	tstl	caught
	jneq	fail

	/* --- 2: IV set: the same overflow traps, having completed first --- */
	movl	$2,r11
	clrl	caught
	movl	$0x7fffffff,r6
	bispsw	$0x20			/* IV */
	addl2	$1,r6
	bicpsw	$0xf0
	tstl	caught
	jeql	fail
	cmpl	r6,$0x80000000		/* a TRAP: the truncated sum was stored */
	jneq	fail
	cmpl	signo,$8
	jneq	fail
	cmpl	code,$2			/* FPE_INTOVF, not the generic subcode 1 */
	jneq	fail

	/* --- 3: MOVPSL reports the enables --- */
	movl	$3,r11
	bispsw	$0xa0			/* IV | DV */
	movpsl	r7
	bicl2	$0xffffff0f,r7
	cmpl	r7,$0xa0
	jneq	fail

	/* --- 4: BICPSW clears them --- */
	movl	$4,r11
	bicpsw	$0xf0
	movpsl	r7
	bicl2	$0xffffff0f,r7
	tstl	r7
	jneq	fail

	/* --- 5: a callee's entry mask bit 13 turns IV on inside it --- */
	movl	$5,r11
	clrl	caught
	calls	$0,ivproc
	tstl	caught
	jeql	fail

	/* --- 6: ...and RET put the caller's (clear) enables back --- */
	movl	$6,r11
	movpsl	r7
	bicl2	$0xffffff0f,r7
	tstl	r7
	jneq	fail
	clrl	caught
	movl	$0x7fffffff,r6
	addl2	$1,r6
	tstl	caught
	jneq	fail			/* must not trap out here */

	/* --- 7: IV alone does not arm DECIMAL overflow --- */
	movl	$7,r11
	clrl	caught
	bispsw	$0x20			/* IV only */
	cvtlp	$1000,$2,pk
	bicpsw	$0xf0
	jvc	fail			/* the digits really were lost */
	tstl	caught
	jneq	fail

	/* --- 8: with DV set it traps --- */
	movl	$8,r11
	clrl	caught
	bispsw	$0x80			/* DV only */
	cvtlp	$1000,$2,pk
	bicpsw	$0xf0
	tstl	caught
	jeql	fail

	/* --- 9: FU clear: a negative underflow gives a CLEAN zero --- */
	movl	$9,r11
	clrl	caught
	movf	tiny,r7
	mulf3	ntiny,r7,fres		/* 2^-80 * -2^-80: too small to represent */
	tstl	caught
	jneq	fail
	tstl	fres
	jneq	fail			/* every bit clear -- not 0x00008000 */

	/* --- 10: FU set: that same underflow faults --- */
	movl	$10,r11
	clrl	caught
	movf	tiny,r7
	movab	4f,resume		/* a FAULT: step the handler over it */
	bispsw	$0x40			/* FU */
	mulf3	ntiny,r7,fres
4:	bicpsw	$0xf0
	tstl	caught
	jeql	fail
	cmpl	code,$5			/* FPE_FLTUND */
	jneq	fail

	/* --- 11: T traps one instruction later.  The trace fault is taken at
	 * the START of an instruction, so the handler must be moved past the
	 * one it is about to re-run. --- */
	movl	$11,r11
	clrl	caught
	movab	6f,resume
	bispsw	$0x10			/* T */
	nop				/* runs: TP is still 0 here */
	nop				/* the fault is taken before THIS one */
6:	bicpsw	$0xf0
	tstl	caught
	jeql	fail
	cmpl	signo,$5		/* SIGTRAP */
	jneq	fail
	cmpl	code,$2			/* TRAP_TRACE */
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

	/* A procedure whose entry mask has bit 13 (IV) set: its own overflow
	 * traps even though the caller left IV clear.  The trap leaves the PC
	 * after the addl2, so the handler returns normally and the ret runs. */
ivproc:	.word	0x2000
	movl	$0x7fffffff,r8
	addl2	$1,r8
	ret

	/* handler(signo, code, scp) -- the 4.2 synthetic form.  scp+20 is the
	 * saved PC; overwrite it when `resume' says the fault would otherwise
	 * re-execute. */
fpe:	.word	0
	movl	$1,caught
	movl	4(ap),signo
	movl	8(ap),code
	tstl	resume
	jeql	1f
	movl	12(ap),r0
	movl	resume,20(r0)
	clrl	resume
1:	ret

	.data
al:	.long	0,0,0,0,0,0
sa:	.long	0,0,0,0,0,0
caught:	.long	0
signo:	.long	0
code:	.long	0
resume:	.long	0
fres:	.long	0
pk:	.long	0,0
	/* F_floating is stored word-swapped: word 0 is sign<<15|exp<<7|frac_hi,
	 * and a value with frac=0 is 2^(exp-129).  exp=0x31 gives 2^-80, whose
	 * square needs exp=-31 -- below the format's minimum of 1. */
tiny:	.word	0x1880,0
ntiny:	.word	0x9880,0
okmsg:	.byte	111,107,10
	.byte	0
