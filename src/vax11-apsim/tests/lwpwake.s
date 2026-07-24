/* _lwp_kill WAKESIG probe (NetBSD personality): a target LWP blocked in a real
 * host read() must be interruptible by a thread-directed signal.  A worker
 * blocks reading an empty pipe; main _lwp_kill(worker, SIGKILL).  With the
 * host-thread poke (pthread_kill of WAKESIG) the read returns EINTR, the signal
 * is delivered on the worker, and the process is killed (rc 137) promptly.
 * Without it the worker would block in read forever and the run would time out.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap
	movl	$0x04,uctx
	movab	worker,uctx+96
	movab	wstacktop,uctx+92
	/* pipe2(&fds,0) */
	movab	fds,al+4
	movl	$0,al+8
	chmk	$453
	jcs	fail
	/* _lwp_create */
	movl	$3,al
	movab	uctx,al+4
	movl	$0,al+8
	movab	wlid,al+12
	chmk	$309
	jcs	fail
	/* give the worker time to enter its blocking read (park with timeout 300ms) */
	movl	$4,al
	movl	$0,al+4
	movl	$0,al+8
	movab	ts,al+12
	movl	$0,al+16
	chmk	$478
	/* _lwp_kill(worker, SIGKILL=9) -- worker is blocked in read() */
	movl	$2,al
	movl	wlid,al+4
	movl	$9,al+8
	chmk	$318
	/* park forever; if WAKESIG interrupts the worker's read it delivers KILL
	 * and the process dies (rc 137).  if not, we deadlock -> timeout. */
loop:	movl	$4,al
	movl	$0,al+4
	movl	$0,al+8
	movl	$0,al+12
	movl	$0,al+16
	chmk	$478
	jbr	loop
fail:	movl	$1,r0
	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt
worker:	movab	wal,ap			/* read(fds[0], buf, 1) -- blocks (pipe empty) */
	movl	fds,wal+4
	movab	buf,wal+8
	movl	$1,wal+12
	chmk	$3
	movl	$0,wal			/* if it ever returns, just exit */
	chmk	$310
	halt
	.data
al:	.long	0,0,0,0,0
wal:	.long	0,0,0,0
uctx:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
ts:	.long	0,0,300000000
fds:	.long	0,0
wlid:	.long	0
buf:	.long	0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
wstacktop:
	.long	0
