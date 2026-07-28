/* Privileged and reserved instructions: covered by FAULTING, not by running.
 *
 * tests/opcov.sh listed these as unexercised, and for most of them "exercise"
 * can only mean "confirm it faults": they need PSL/PCB/SCB/MMU state a
 * user-mode simulator does not have.  That is still worth pinning.  apsim
 * decodes every one of them explicitly so the diagnostic can name the
 * instruction, and each of those arms is a place where a missing `break' or a
 * wrong signal would go unnoticed -- the instruction would fall through to the
 * "unimplemented opcode" path, which does not fault, it ABORTS the simulator.
 * A guest that executes stray data (a jump into a table, a corrupted return
 * address) hits exactly these bytes, and it must get SIGILL and a chance to
 * handle it, not have the emulator exit from under it.
 *
 *    1 halt      2 ldpctx    3 svpctx    4 prober    5 probew
 *    6 chme      7 chms      8 chmu      9 mtpr     10 mfpr
 *   11 xfc      12 bugw     13 bugl
 *
 * Check 11 is placed with DATA after the 0xfc byte on purpose.  XFC consumes no
 * operand specifier on real hardware -- it is an opcode the processor does not
 * implement, so it faults and looks at nothing after itself.  as/instrs
 * declares one operand for it, which costs as and das nothing but made apsim
 * read the following byte as an addressing mode.  That is the difference
 * between reporting "you are executing data" and reporting a segmentation
 * fault at an address the program never mentioned.
 *
 *   14 rei is the exception: apsim implements it, so it is checked by running.
 *      A PSL and a PC are pushed and REI must land on that PC with exactly the
 *      condition codes from that PSL.
 *
 * Each faulting case installs `resume' first: these are FAULTS, so the PC is
 * left on the instruction and returning from the handler would re-run it
 * forever.  The handler moves the saved PC (sigcontext+20) to the label after
 * the instruction instead, which also means the probe never has to know how
 * many bytes any of them occupies.
 *
 * __sigaction_sigtramp=340 with vers != 3, so delivery is the synthetic 4.2
 * form: handler(signo, code, scp).  NetBSD SIGILL=4.  r11 holds the check id;
 * on failure it becomes the exit code.  Prints exactly "ok".
 * Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	movab	ill,sa			/* sigaction(SIGILL, &sa, 0, 0, 0) */
	movl	$0,sa+4
	movl	$0,sa+8
	movl	$0,sa+12
	movl	$0,sa+16
	movl	$0,sa+20
	pushl	$0			/* vers: not 3 -> synthetic delivery */
	pushl	$0			/* tramp */
	pushl	$0			/* osa */
	pushab	sa
	pushl	$4
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail

	/* --- 1: halt --- */
	movl	$1,r11
	clrl	caught
	movab	1f,resume
	halt
1:	tstl	caught
	jeql	fail

	/* --- 2: ldpctx --- */
	movl	$2,r11
	clrl	caught
	movab	1f,resume
	ldpctx
1:	tstl	caught
	jeql	fail

	/* --- 3: svpctx --- */
	movl	$3,r11
	clrl	caught
	movab	1f,resume
	svpctx
1:	tstl	caught
	jeql	fail

	/* --- 4: prober --- */
	movl	$4,r11
	clrl	caught
	movab	1f,resume
	prober	$0,$4,(sp)
1:	tstl	caught
	jeql	fail

	/* --- 5: probew --- */
	movl	$5,r11
	clrl	caught
	movab	1f,resume
	probew	$0,$4,(sp)
1:	tstl	caught
	jeql	fail

	/* --- 6: chme --- */
	movl	$6,r11
	clrl	caught
	movab	1f,resume
	chme	$0
1:	tstl	caught
	jeql	fail

	/* --- 7: chms --- */
	movl	$7,r11
	clrl	caught
	movab	1f,resume
	chms	$0
1:	tstl	caught
	jeql	fail

	/* --- 8: chmu --- */
	movl	$8,r11
	clrl	caught
	movab	1f,resume
	chmu	$0
1:	tstl	caught
	jeql	fail

	/* --- 9: mtpr --- */
	movl	$9,r11
	clrl	caught
	movab	1f,resume
	mtpr	r0,r1
1:	tstl	caught
	jeql	fail

	/* --- 10: mfpr --- */
	movl	$10,r11
	clrl	caught
	movab	1f,resume
	mfpr	r0,r1
1:	tstl	caught
	jeql	fail

	/* --- 11: xfc --- */
	movl	$11,r11
	clrl	caught
	movab	1f,resume
	/* 0x9f 0x20000000 read as an addressing mode is absolute-deferred
	 * through an unmapped address; read as what it is -- data after an
	 * unimplemented opcode -- it is never looked at. */
	.byte	0xfc
	.byte	0x9f
	.long	0x20000000
1:	tstl	caught
	jeql	fail

	/* --- 12: bugw --- */
	movl	$12,r11
	clrl	caught
	movab	1f,resume
	bugw	$0
1:	tstl	caught
	jeql	fail

	/* --- 13: bugl --- */
	movl	$13,r11
	clrl	caught
	movab	1f,resume
	bugl	$0
1:	tstl	caught
	jeql	fail

	/* every one of the thirteen faulted, and none was reported twice */
	cmpl	total,$13
	jneq	fail

	/* --- 14: rei restores the PC and the condition codes from the stack.
	 * The PSL sits above the PC, so it is pushed first.  0x0f sets all four
	 * condition codes; the trap enables stay clear, which matters because a
	 * PSL with T set would make the very next instruction trace-fault. --- */
	movl	$14,r11
	clrl	caught
	pushl	$0x0f			/* PSL at (sp)+4 */
	pushab	1f			/* new PC at (sp) */
	rei
	jbr	fail			/* rei must not fall through */
1:	movpsl	r0			/* capture before anything clobbers them */
	bicl2	$0xfffffff0,r0
	cmpl	r0,$0x0f
	jneq	fail
	tstl	caught
	jneq	fail			/* rei is implemented: it must NOT fault */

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

	/* handler(signo, code, scp): scp+20 is the saved PC.  These are faults,
	 * so it still points AT the instruction; move it to `resume'. */
ill:	.word	0
	movl	$1,caught
	incl	total
	movl	12(ap),r0
	movl	resume,20(r0)
	ret

	.data
al:	.long	0,0,0,0,0,0
sa:	.long	0,0,0,0,0,0
caught:	.long	0
total:	.long	0
resume:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
