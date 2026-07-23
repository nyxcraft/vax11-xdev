/* LWP cooperative-blocking probe (NetBSD personality).
 *
 * main blocks in read() on an empty pipe while the worker is the only LWP
 * that can fill it.  Under cooperative scheduling a naive blocking read()
 * would freeze the whole process -- the worker could never run, a deadlock.
 * apsim yields instead: a read that would block, with another LWP runnable,
 * backs up and re-issues so the other LWP runs.  So:
 *
 *   main:   _lwp_create(worker); read(pipe) -> would block -> YIELD to worker
 *   worker: write(pipe,"1"); _lwp_exit
 *   main:   read completes with "1"; _lwp_wait reaps the worker
 *
 * Prints "ok" (read got '1'); a regression would hang (killed by timeout).
 *
 * ucontext (vax,104B): flags@0, gregs@36 (pc@96, sp@92); _UC_CPU=0x04.
 * pipe2=453(fds[2],flags), read=3, write=4, _lwp_create=309/_wait=312/_exit=310.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	movl	$2,al			/* pipe2(&fds, 0) */
	movab	fds,al+4
	movl	$0,al+8
	chmk	$453
	jcs	fail

	movl	$0x04,uctx		/* worker start context */
	movab	worker,uctx+96
	movab	wstacktop,uctx+92
	movl	$3,al			/* _lwp_create(&uctx, 0, &wlid) */
	movab	uctx,al+4
	movl	$0,al+8
	movab	wlid,al+12
	chmk	$309
	jcs	fail

	/* read one byte from the pipe -- empty now, so this must yield to the
	 * worker (the only LWP that will write it) rather than block forever */
	movl	$3,al
	movl	fds,al+4		/* fds[0] = read end */
	movab	rbuf,al+8
	movl	$1,al+12
	chmk	$3
	jcs	fail
	cmpb	rbuf,$0x31		/* got '1' from the worker? */
	jneq	fail

	movl	$2,al			/* _lwp_wait(0, &dep) */
	movl	$0,al+4
	movab	dep,al+8
	chmk	$312
	jcs	fail

	movl	$3,al			/* write "ok\n" */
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

	/* worker: write "1" into the pipe, then exit */
worker:	movab	wal,ap
	movb	$0x31,wbuf
	movl	$3,wal
	movl	fds+4,wal+4		/* fds[1] = write end */
	movab	wbuf,wal+8
	movl	$1,wal+12
	chmk	$4
	movl	$0,wal			/* _lwp_exit */
	chmk	$310
	halt

	.data
al:	.long	0,0,0,0,0
wal:	.long	0,0,0,0,0
uctx:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
fds:	.long	0,0
wlid:	.long	0
dep:	.long	0
rbuf:	.long	0
wbuf:	.long	0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
wstacktop:
	.long	0
okmsg:	.byte	111,107,10
	.byte	0
