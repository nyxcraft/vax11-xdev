/* Blocking a tty stop signal must HOLD it, not throw it away -- and must not
 * speak for the other LWPs.
 *
 * apsim mirrors the guest's handling of SIGTSTP/SIGTTIN/SIGTTOU to the host,
 * because the host kernel is the one that decides what a background process
 * gets when it touches the tty, and for an orphaned process group it turns
 * "would stop" into ENOTTY.  A shell that blocks SIGTTOU around tcsetpgrp
 * needs that block to reach the host or it livelocks: the host raises SIGTTOU
 * on the tty operation, the guest cannot deliver it (blocked), the call
 * restarts, forever.
 *
 * The mirror used to push BOTH the guest's ignore and the guest's block through
 * host sigaction(), which is wrong twice over:
 *
 *  - sigaction sets a disposition, and SIG_IGN DISCARDS.  So blocking a signal
 *    -- which by definition means "hold it for me until I am ready" -- threw
 *    away any real one that arrived meanwhile.  Unblocking then delivered
 *    nothing, because there was nothing left to deliver.
 *  - a disposition is per-PROCESS while a guest's blocked mask is per-LWP, so
 *    one LWP blocking SIGTTOU silently changed the rules for every sibling,
 *    and the next sibling to touch its own mask flipped them back and returned
 *    the blocking LWP to the livelock.
 *
 * The blocked mask now goes to pthread_sigmask, which is per-thread and is what
 * the host kernel's tty check actually reads; sigaction carries only the
 * disposition, which really is process-wide on both sides.
 *
 *   1  a signal raised while BLOCKED is delivered after unblocking, not lost
 *   2  the same for SIGTSTP and SIGTTIN -- all three take the same path
 *   3  a guest SIG_IGN still discards, because that is what ignoring means
 *   4  a second LWP blocking SIGTTOU does not stop THIS LWP from receiving it
 *
 * The signal has to come from ANOTHER PROCESS.  apsim services kill(self)
 * entirely inside itself -- straight into the pending set, never touching the
 * host -- so a self-raise exercises the guest-side mask and says nothing about
 * the mirror.  Each check therefore forks a child whose only job is to signal
 * its parent, which is the path a real SIGTTOU from the tty driver takes.
 *
 * No pty needed even so: this is about what the mask MEANS, not about the tty
 * rule it exists to satisfy (run.sh's jcshell covers that end to end).
 *
 * NetBSD SIGTSTP=18 SIGTTIN=21 SIGTTOU=22; SIG_BLOCK=1 SIG_UNBLOCK=2.
 * sigset_t is four words, of which apsim uses the first.
 * __sigaction_sigtramp=340, __sigprocmask14=293, kill=37, getpid=20,
 * getppid=39, fork=2, wait4=449, _lwp_create=309.  r11 holds the check id; on failure it becomes the exit
 * code.  Prints exactly "ok".  Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	pushl	$0			/* getpid() */
	pushl	$0
	movl	sp,ap
	chmk	$20
	movl	r0,mypid

	/* handlers for all three */
	movl	$18,r6
1:	movab	hdlr,sa
	movl	$0,sa+4
	movl	$0,sa+8
	movl	$0,sa+12
	movl	$0,sa+16
	movl	$0,sa+20
	pushl	$0			/* vers != 3 -> synthetic delivery */
	pushl	$0
	pushl	$0
	pushab	sa
	pushl	r6
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail
	cmpl	r6,$18
	jneq	2f
	movl	$21,r6
	jbr	1b
2:	cmpl	r6,$21
	jneq	3f
	movl	$22,r6
	jbr	1b
3:

	/* --- 1: SIGTTOU raised while blocked survives until unblocked --- */
	movl	$1,r11
	movl	$22,signum
	jsb	blkraise
	tstl	caught
	jneq	fail			/* must NOT have been delivered yet */
	jsb	unblk
	tstl	caught
	jeql	fail			/* ...and must arrive once unblocked */
	cmpl	lastsig,$22
	jneq	fail

	/* --- 2: the same for SIGTSTP and SIGTTIN --- */
	movl	$2,r11
	movl	$18,signum
	jsb	blkraise
	tstl	caught
	jneq	fail
	jsb	unblk
	tstl	caught
	jeql	fail
	cmpl	lastsig,$18
	jneq	fail

	movl	$21,signum
	jsb	blkraise
	tstl	caught
	jneq	fail
	jsb	unblk
	tstl	caught
	jeql	fail
	cmpl	lastsig,$21
	jneq	fail

	/* --- 3: an IGNORED signal really is discarded.  Install SIG_IGN for
	 * SIGTTOU, raise it unblocked, and nothing must arrive -- this is the
	 * half that legitimately belongs in the host disposition, and the check
	 * that the fix did not simply stop mirroring. --- */
	movl	$3,r11
	movl	$1,sa			/* SIG_IGN */
	movl	$0,sa+4
	movl	$0,sa+8
	movl	$0,sa+12
	movl	$0,sa+16
	movl	$0,sa+20
	pushl	$0
	pushl	$0
	pushl	$0
	pushab	sa
	pushl	$22
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail
	clrl	caught
	movl	$22,signum
	jsb	sigfromchild
	tstl	caught
	jneq	fail			/* ignored means gone */

	/* put the handler back for check 4 */
	movab	hdlr,sa
	movl	$0,sa+4
	movl	$0,sa+8
	movl	$0,sa+12
	movl	$0,sa+16
	movl	$0,sa+20
	pushl	$0
	pushl	$0
	pushl	$0
	pushab	sa
	pushl	$22
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail

	/* --- 4: a sibling LWP blocking SIGTTOU must not block it here.  The
	 * worker blocks SIGTTOU for itself and holds it until told to go; this LWP,
	 * which has it unblocked, raises it and must receive it. --- */
	movl	$4,r11
	movab	al,ap			/* this block uses the static arg list, not
					 * the pushed one the checks above left */
	movl	$0x04,uctx		/* _UC_CPU */
	movab	worker,uctx+96
	movab	wstacktop,uctx+92
	movl	$3,al			/* _lwp_create(&uctx, 0, &wlid) */
	movab	uctx,al+4
	movl	$0,al+8
	movab	wlid,al+12
	chmk	$309
	jcs	fail

	movl	$600000,r6		/* let the worker reach its block */
5:	sobgtr	r6,5b
	tstl	wready
	jeql	fail			/* the worker really did run */

	clrl	caught
	movl	$22,signum
	jsb	sigfromchild
	tstl	caught
	jeql	fail			/* delivered here, despite the sibling */

	/* Let the worker go and wait for it.  Leaving a thread spinning at exit
	 * is untidy on its own, and LeakSanitizer says so out loud ("Running
	 * thread was not suspended"), which would fail the harness's exact-output
	 * check under `make SAN=1'. */
	movl	$1,wquit
	movab	al,ap
	movl	$2,al			/* _lwp_wait(wlid, 0) */
	movl	wlid,al+4
	movl	$0,al+8
	chmk	$312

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

	/* block signum, raise it, and leave it blocked */
blkraise:
	movl	sp,savesp
	clrl	caught
	movl	$1,r0
	movl	signum,r1
	decl	r1
	ashl	r1,r0,mask		/* 1 << (signum-1) */
	movl	$0,mask+4
	movl	$0,mask+8
	movl	$0,mask+12
	pushl	$0			/* sigprocmask(SIG_BLOCK, &mask, 0) */
	pushab	mask
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$293
	movl	savesp,sp
	jsb	sigfromchild		/* have a CHILD raise it, so it is a real
					 * host signal and the mirror is what
					 * decides whether we ever see it */
	rsb

unblk:	movl	sp,savesp
	pushl	$0			/* sigprocmask(SIG_UNBLOCK, &mask, 0) */
	pushab	mask
	pushl	$2
	pushl	$3
	movl	sp,ap
	chmk	$293
	movl	$400000,r6
1:	sobgtr	r6,1b
	movl	savesp,sp
	rsb

	/* Fork a child that signals us with `signum', reap it, and give the
	 * signal time to arrive.  apsim delivers kill(self) internally without
	 * consulting the host at all, so a self-raise would not test the mirror;
	 * a signal from another process is the same path the tty driver's
	 * SIGTTOU takes. */
sigfromchild:
	movl	sp,savesp2
	pushl	$0			/* fork(): r1 = 0 parent / 1 child */
	movl	sp,ap
	chmk	$2
	jcs	1f
	tstl	r1
	jneq	2f			/* child */

	pushl	$0			/* parent: wait4(-1,0,0,0) */
	pushl	$0
	pushl	$0
	pushl	$-1
	pushl	$4
	movl	sp,ap
	chmk	$449
	movl	$400000,r6		/* if it were going to arrive, it would */
3:	sobgtr	r6,3b
1:	movl	savesp2,sp
	rsb

2:	pushl	$0			/* child: getppid() */
	pushl	$0
	movl	sp,ap
	chmk	$39
	movl	r0,r7
	pushl	signum			/* kill(parent, signum) */
	pushl	r7
	pushl	$2
	movl	sp,ap
	chmk	$37
	pushl	$0			/* _exit(0) */
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* handler(signo, code, scp) */
hdlr:	.word	0
	movl	$1,caught
	movl	4(ap),lastsig
	ret

	/* The worker blocks SIGTTOU for ITSELF and then never leaves.  An LWP
	 * entry point is not a procedure, so no entry mask here. */
worker:	movab	wal,ap
	movl	$1,wmask
	movl	$0,wmask+4
	movl	$0,wmask+8
	movl	$0,wmask+12
	ashl	$21,wmask,wmask		/* 1 << (22-1) */
	movl	$3,wal			/* sigprocmask(SIG_BLOCK, &wmask, 0) */
	movl	$1,wal+4
	movab	wmask,wal+8
	movl	$0,wal+12
	chmk	$293
	movl	$1,wready
1:	tstl	wquit			/* hold the block until main is done with it */
	jneq	2f
	jbr	1b
2:	movl	$0,wal			/* _lwp_exit() */
	chmk	$310
	halt

	.data
al:	.long	0,0,0,0,0,0
wal:	.long	0,0,0,0,0,0
sa:	.long	0,0,0,0,0,0
mask:	.long	0,0,0,0
wmask:	.long	0,0,0,0
mypid:	.long	0
signum:	.long	0
caught:	.long	0
lastsig: .long	0
savesp:	.long	0
savesp2: .long	0
wready:	.long	0
wquit:	.long	0
wlid:	.long	0
uctx:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0
wstacktop:
	.long	0
okmsg:	.byte	111,107,10
	.byte	0
