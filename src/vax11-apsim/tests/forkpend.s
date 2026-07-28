/* Fork must not carry the parent's pending signals into the child (POSIX).
 *
 * The parent blocks SIGUSR1(30), raises it (now pending AND blocked), then
 * forks.  The child unblocks SIGUSR1: if it wrongly inherited the pending
 * signal, delivery fires immediately -- SIGUSR1 has no handler, so SIG_DFL
 * terminates the child before it can print "ok".  With the fix the child's
 * pending set is empty, unblock is a no-op, and the child prints "ok" and
 * exits 0.  The parent just reaps and exits; only the surviving child writes.
 *
 * NetBSD signal numbering: SIGUSR1 = 30, so the sigset_t bit is 1<<29 in word 0.
 * Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0

	/* __sigprocmask14(SIG_BLOCK=1, &uset, 0) */
	pushl	$0
	pushab	uset
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$293
	jcs	fail

	/* kill(getpid(), SIGUSR1) -- raise it while blocked -> pending */
	pushl	$0
	movl	sp,ap
	chmk	$20			/* getpid -> r0 */
	pushl	$30
	pushl	r0
	pushl	$2
	movl	sp,ap
	chmk	$37			/* kill */
	jcs	fail

	/* fork(): r1 = 0 parent / 1 child */
	pushl	$0
	movl	sp,ap
	chmk	$2
	jcs	fail
	tstl	r1
	jneq	child

	/* parent: wait4(-1, &st, 0, 0); exit 0 */
	pushl	$0
	pushl	$0
	pushab	st
	pushl	$-1
	pushl	$4
	movl	sp,ap
	chmk	$449			/* __wait450 */
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1			/* exit(0) */
	halt

child:	/* __sigprocmask14(SIG_UNBLOCK=2, &uset, 0) -- fatal iff pending was inherited */
	pushl	$0
	pushab	uset
	pushl	$2
	pushl	$3
	movl	sp,ap
	chmk	$293

	/* survived: write(1,"ok\n",3); exit 0 */
	pushl	$3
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

fail:	pushl	$1
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

uset:	.long	0x20000000, 0, 0, 0
st:	.long	0
okmsg:	.byte	111, 107, 10
	.byte	0
