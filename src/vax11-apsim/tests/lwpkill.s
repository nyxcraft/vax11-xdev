/* _lwp_kill thread-directed routing probe (NetBSD personality).
 *
 * Proves _lwp_kill(lwp, sig) is delivered to the TARGET LWP and gated by the
 * TARGET's signal mask -- not the process-wide behaviour where any unblocking
 * thread would take it.  Setup:
 *
 *   main   creates a worker (which inherits SIGUSR1 UNBLOCKED), then BLOCKS
 *          SIGUSR1 in its own per-LWP mask, then _lwp_kill(mainlid=1, SIGUSR1)
 *          -- aimed at itself, where it is blocked.
 *   worker announces it ran and busy-loops, so it is scheduled repeatedly with
 *          SIGUSR1 unblocked -- every chance to (wrongly) deliver the signal.
 *
 * SIGUSR1's default action is terminate.  If the signal were process-directed,
 * the worker would deliver it and the process would die before main prints.
 * With per-LWP routing it stays pending on main (blocked there), the worker
 * never touches it, and main survives to print "ok".  (main exits with the
 * signal still pending-but-blocked, which just discards it.)
 *
 * SIGUSR1 = guest signal 30, so sigmask = 1<<29 = 0x20000000.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* create the worker FIRST, so it inherits main's still-unblocked mask */
	movl	$0x04,uctx		/* _UC_CPU */
	movab	worker,uctx+96		/* greg pc */
	movab	wstacktop,uctx+92	/* greg sp */
	movl	$3,al			/* _lwp_create(&uctx,0,&wlid) */
	movab	uctx,al+4
	movl	$0,al+8
	movab	wlid,al+12
	chmk	$309
	jcs	fail

	/* block SIGUSR1 in MAIN's per-LWP mask: __sigprocmask14(SIG_BLOCK,&set,0) */
	movl	$0x20000000,blkset	/* sigmask(30) */
	movl	$1,al+4			/* how = SIG_BLOCK */
	movab	blkset,al+8		/* set */
	movl	$0,al+12		/* oset = NULL */
	chmk	$293
	jcs	fail

	/* _lwp_kill(mainlid=1, SIGUSR1=30) -- thread-directed at main (blocked) */
	movl	$1,al+4
	movl	$30,al+8
	chmk	$318
	jcs	fail

	/* let the worker run repeatedly; if SIGUSR1 were process-directed it would
	 * deliver here (default action terminates the whole process) */
	movl	$1000000,r6
dloop:	sobgtr	r6,dloop

	tstl	wran			/* did the worker actually get scheduled? */
	jeql	fail			/* if not, the test proved nothing */

	/* still alive: the signal stayed pending on main, not delivered by the
	 * worker -- per-LWP routing confirmed */
	movl	$3,al			/* write(1,"ok\n",3) */
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	$1,r0
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	/* worker: SIGUSR1 unblocked (inherited); announce, then busy-loop */
worker:	movab	wal,ap
	movl	$1,wran
wl:	incl	wcount
	jbr	wl

	.data
al:	.long	0,0,0,0,0
wal:	.long	0,0
uctx:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
wlid:	.long	0
blkset:	.long	0,0,0,0
wran:	.long	0
wcount:	.long	0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
wstacktop:
	.long	0
okmsg:	.byte	111,107,10
	.byte	0
