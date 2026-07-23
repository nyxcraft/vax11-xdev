/* LWP park/unpark ping-pong probe (NetBSD personality).
 *
 * main and a worker alternate bumping a shared counter, coordinating purely
 * with _lwp_park / _lwp_unpark -- the libpthread rendezvous primitive:
 *
 *   main   x5:  _lwp_unpark(worker); _lwp_park()
 *   worker x5:  _lwp_park();  ball++;  _lwp_unpark(main)
 *
 * This exercises both the token path (unpark arrives before the target parks)
 * and waking a genuinely-parked LWP.  After five rounds main checks ball==5,
 * reaps the worker, prints "ok".  Cooperative scheduling means exactly one
 * LWP runs at a time, switching at each park.
 *
 * ucontext (vax, 104 bytes): flags@0, gregs@36 (r0-r11, ap@84, fp@88, sp@92,
 * pc@96, psl@100); _UC_CPU=0x04.  _lwp_park=478(clockid,flags,ts,unpark,...);
 * _lwp_unpark=321(lid,hint); _lwp_create=309; _lwp_wait=312; _lwp_exit=310.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap
	movl	$0x04,uctx		/* _UC_CPU */
	movab	worker,uctx+96		/* pc */
	movab	wstacktop,uctx+92	/* sp */
	movl	$3,al			/* _lwp_create(&uctx,0,&wlid) */
	movab	uctx,al+4
	movl	$0,al+8
	movab	wlid,al+12
	chmk	$309
	jcs	fail

	movl	$5,r6			/* rounds */
mloop:	movl	$2,al			/* _lwp_unpark(wlid, 0) */
	movl	wlid,al+4
	movl	$0,al+8
	chmk	$321
	jcs	fail
	jsb	park			/* _lwp_park() */
	sobgtr	r6,mloop

	cmpl	ball,$5			/* worker bumped it five times */
	jneq	fail
	movl	$2,al			/* _lwp_wait(0,&dep) -> reap the worker */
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

	/* _lwp_park() with no timeout, no inline unpark; retry on EINTR */
park:	movl	$4,al
	movl	$0,al+4			/* clockid */
	movl	$0,al+8			/* flags */
	movl	$0,al+12		/* ts = NULL */
	movl	$0,al+16		/* unpark = 0 */
	chmk	$478
	jcc	pdone
	cmpl	r0,$4			/* EINTR? retry */
	jeql	park
pdone:	rsb

	/* worker LWP: ap=0 on entry */
worker:	movab	wal,ap
	movl	$5,r7
wloop:	jsb	wpark			/* _lwp_park() */
	incl	ball			/* bump the shared counter */
	movl	$2,wal			/* _lwp_unpark(mainlid=1, 0) */
	movl	$1,wal+4
	movl	$0,wal+8
	chmk	$321
	sobgtr	r7,wloop
	movl	$0,wal			/* _lwp_exit() */
	chmk	$310
	halt
wpark:	movl	$4,wal
	movl	$0,wal+4
	movl	$0,wal+8
	movl	$0,wal+12
	movl	$0,wal+16
	chmk	$478
	jcc	wpdone
	cmpl	r0,$4
	jeql	wpark
wpdone:	rsb

	.data
al:	.long	0,0,0,0,0
wal:	.long	0,0,0,0,0
uctx:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
wlid:	.long	0
dep:	.long	0
ball:	.long	0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
wstacktop:
	.long	0
okmsg:	.byte	111,107,10
	.byte	0
