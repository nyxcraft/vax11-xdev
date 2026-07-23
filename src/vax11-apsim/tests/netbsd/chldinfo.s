/* Native-frame SIGCHLD siginfo probe (NetBSD personality).
 *
 * Installs a SIGCHLD handler through __sigaction_sigtramp vers 3 with a
 * hand-written vers-3 trampoline (callg (ap),(fp); setcontext), forks a
 * child that exits 42, and asserts the handler's siginfo_t body carries
 * the real story: si_signo=20, si_code=CLD_EXITED(1), si_pid=the pid fork
 * returned, si_status=42.  Also exercises setcontext-return into a spin
 * loop.  Position-independent: the sigaction struct is built on the stack
 * (a static .long handler would hold the pre-relocation a.out address);
 * label operands assemble PC-relative.
 *
 * siginfo_t (NetBSD/vax): signo@0 code@4 errno@8, _child pid@12 uid@16
 * status@20.  struct sigaction: handler@0 mask@4[16] flags@20.
 */
	.text
	.globl	_main
_main:
	nop				/* e_entry+2 skips the entry-mask slot */
	nop
	/* build struct sigaction on the stack: flags, mask[4], handler */
	pushl	$0x40			/* sa_flags = SA_SIGINFO */
	pushl	$0
	pushl	$0
	pushl	$0
	pushl	$0			/* sa_mask (16 bytes, empty) */
	movab	handler,r0
	pushl	r0			/* sa_handler; sp = &sa */
	movl	sp,r6
	/* __sigaction_sigtramp(SIGCHLD=20, &sa, 0, tramp, 3) */
	pushl	$3
	movab	tramp,r0
	pushl	r0
	pushl	$0
	pushl	r6
	pushl	$20
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail
	chmk	$2			/* fork() */
	jcs	fail
	tstl	r1
	jneq	child			/* r1==1 in the child */
	movl	r0,cpid
spin:	tstl	flag			/* wait for the handler (tests setcontext */
	jeql	spin			/* resuming a compute loop, too) */
	cmpl	gotsig,$20		/* si_signo == SIGCHLD */
	jneq	fail
	cmpl	gotcode,$1		/* si_code == CLD_EXITED */
	jneq	fail
	cmpl	gotpid,cpid		/* si_pid == the forked child */
	jneq	fail
	cmpl	gotstat,$42		/* si_status == the child's exit code */
	jneq	fail
	pushl	$3			/* write(1, "ok\n", 3) */
	movab	okmsg,r0
	pushl	r0
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
fail:	pushl	$1
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
child:	pushl	$42			/* exit(42) */
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* handler(signo, &siginfo, &ucontext) -- entered via the trampoline's
	 * callg, so ap points at the kernel-built {3, sig, sip, ucp} list */
handler:
	.word	0
	movl	4(ap),gotsig
	movl	8(ap),r1		/* r1 = &siginfo */
	movl	4(r1),gotcode
	movl	12(r1),gotpid
	movl	20(r1),gotstat
	movl	$1,flag
	ret

	/* vers-3 trampoline, as libc's __sigtramp_siginfo_3: the kernel enters
	 * HERE with fp = handler and ap = sp = the callg argument list */
tramp:	nop
	nop
	callg	(ap),(fp)
	addl2	$8,ap			/* 4(ap) now = &ucontext */
	chmk	$308			/* setcontext -- never returns */
	halt

cpid:	.long	0
flag:	.long	0
gotsig:	.long	0
gotcode:
	.long	0
gotpid:	.long	0
gotstat:
	.long	0
okmsg:	.byte	111,107,10
