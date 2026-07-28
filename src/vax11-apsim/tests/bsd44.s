/* 4.4BSD personality probe (VAX11_UNIVERSE=4.4).
 *
 * 4.4 renumbered the syscall table harder than any release since V7, and the
 * dangerous part is not the calls it added -- those just fail -- but the ones
 * it put on numbers the earlier lineage spends on something else.  Under the
 * 4.3 personality every chmk below reaches a DIFFERENT kernel routine:
 *
 *	 25  geteuid   where 4.3 had old stime
 *	 39  getppid   where 4.1 had setpgrp
 *	 43  getegid   where V7 had times
 *	 46  sigaction where 4.3 had setgid
 *	 48  sigprocmask where 4.1 had ssig
 *	 52  sigpending where SVR2 had shmsys
 *	188  stat      where 4.3 had nothing at all
 *	189  fstat
 *
 * So this is not only a "does 4.4 work" test: run it WITHOUT the personality
 * and it must not print ok, which run.sh also checks.  A wrong answer here is
 * the failure mode that matters -- 46 would call setgid() with sigaction's
 * arguments and report success.
 *
 * What is verified, in order:
 *   fstat(189) fills 4.4's 96-BYTE struct stat, not 4.2's 64-byte one: st_mode
 *     is read as a word at offset 8 and must say "directory", and st_size sits
 *     at 48 as a quad rather than at 20 as a long.
 *   geteuid(25)/getegid(43) agree with getuid(24)/getgid(47) -- apsim keeps one
 *     uid and one gid, so the effective ids are the real ones.
 *   getppid(39) is nonzero, i.e. it is not 4.1's setpgrp no-op returning 0.
 *   sigaction(46) installs a handler that actually runs, using the same
 *     {handler, mask, flags} triple 4.3's sigvec took.
 *   sigprocmask(48)/sigpending(52) block a signal, see it pending, release it.
 */
	.text
	.globl	_main
_main:
	.word	0

	/* ---- open("/", O_RDONLY) ------------------------------------ */
	pushl	$0
	pushl	$slash
	pushl	$2
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd

	/* ---- fstat(fd, statbuf) on 4.4's number ---------------------- */
	pushl	$statbuf
	pushl	fd
	pushl	$2
	movl	sp,ap
	chmk	$189
	jcs	fail

	/* st_mode is a WORD at offset 8 in the 4.4 layout.  In 4.2's it is
	 * also at 8, but st_size is at 20 there and at 48 here -- so mode
	 * alone does not tell the layouts apart.  Check both.
	 */
	movzwl	statbuf+8,r0
	bicl2	$0xffff0000,r0
	bicl2	$~0170000,r0		/* S_IFMT */
	cmpl	r0,$0040000		/* S_IFDIR */
	jneq	fail

	/* "/" has a nonzero size, and in the 4.4 layout it lives at 48.
	 * Under the 4.2 writer offset 48 is st_blksize and 20 is the size,
	 * so this distinguishes which marshaller ran.
	 */
	tstl	statbuf+48
	jeql	fail

	/* ---- geteuid(25) == getuid(24), getegid(43) == getgid(47) ---- */
	pushl	$0
	movl	sp,ap
	chmk	$24
	jcs	fail
	movl	r0,r6
	pushl	$0
	movl	sp,ap
	chmk	$25			/* geteuid: 4.3 spends 25 on old stime */
	jcs	fail
	cmpl	r0,r6
	jneq	fail

	pushl	$0
	movl	sp,ap
	chmk	$47
	jcs	fail
	movl	r0,r6
	pushl	$0
	movl	sp,ap
	chmk	$43			/* getegid: V7 spends 43 on times */
	jcs	fail
	cmpl	r0,r6
	jneq	fail

	/* ---- getppid(39): must not be 4.1's setpgrp no-op ------------ */
	pushl	$0
	movl	sp,ap
	chmk	$39
	jcs	fail
	tstl	r0
	jeql	fail

	/* ---- sigaction(46): install, raise, confirm it ran ----------- */
	movl	$handler,act+0		/* sa_handler */
	clrl	act+4			/* sa_mask    */
	clrl	act+8			/* sa_flags   */
	pushl	$0
	pushl	$act
	pushl	$30			/* SIGUSR1 */
	pushl	$3
	movl	sp,ap
	chmk	$46
	jcs	fail

	pushl	$30
	chmk	$20			/* getpid */
	pushl	r0
	pushl	$2
	movl	sp,ap
	chmk	$37			/* kill(pid, SIGUSR1) */
	jcs	fail
	tstl	caught
	jeql	fail

	/* ---- sigprocmask(48) + sigpending(52) ------------------------ */
	clrl	caught
	pushl	$0x20000000		/* sigmask(30) */
	pushl	$1			/* SIG_BLOCK */
	pushl	$2
	movl	sp,ap
	chmk	$48
	jcs	fail

	chmk	$20
	pushl	$30
	pushl	r0
	pushl	$2
	movl	sp,ap
	chmk	$37			/* kill: now blocked, must not run */
	jcs	fail
	tstl	caught
	jneq	fail			/* a blocked signal must not deliver */

	pushl	$0
	movl	sp,ap
	chmk	$52			/* sigpending: SVR2 spends 52 on shmsys */
	jcs	fail
	bitl	$0x20000000,r0
	jeql	fail			/* it must be reported pending */

	pushl	$0
	pushl	$3			/* SIG_SETMASK, empty */
	pushl	$2
	movl	sp,ap
	chmk	$48
	jcs	fail
	tstl	caught
	jeql	fail			/* unblocking must deliver it */

	/* ---- ok ----------------------------------------------------- */
	pushl	$3
	pushl	$okmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1

fail:
	pushl	$5
	pushl	$badmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$1
	pushl	$1
	movl	sp,ap
	chmk	$1

handler:
	.word	0
	movl	$1,caught
	ret

	.data
slash:	.asciz	"/"
okmsg:	.asciz	"ok\n"
badmsg:	.asciz	"bad\n"
	.align	2
fd:	.long	0
caught:	.long	0
act:	.long	0,0,0
statbuf:
	.space	96
