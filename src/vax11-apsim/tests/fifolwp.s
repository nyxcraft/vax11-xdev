/* open(2) must release the GIL, because open BLOCKS.
 *
 * apsim runs one host thread per guest LWP behind a global lock and drops that
 * lock around every host call that can block, so a sibling keeps running.
 * Every blocking syscall did so except open and openat -- and open blocks on a
 * FIFO until a peer arrives, on a tty waiting for carrier, on any device that
 * waits.  open_apply_lock, three lines further on, had always dropped the lock
 * for its flock, which is the same argument one step later.
 *
 * The consequence is not slowness, it is a deadlock the hardware does not have.
 * Opening the read end of a FIFO parks the LWP inside the kernel holding the
 * GIL; the sibling that would open the write end can never run; and the first
 * LWP waits forever for something only that sibling could do.
 *
 *   1  a worker LWP opens the WRITE end of a FIFO (blocks until a reader),
 *      main opens the READ end, and both complete
 *   2  the pipe really is connected: a byte written by main comes back to the
 *      worker, so what was opened is one FIFO and not two unrelated fds
 *
 * Without the fix this does not fail, it HANGS -- the harness applies a
 * timeout, which is the honest way to observe a deadlock.
 *
 * mkfifo=132 (mknod with S_IFIFO), open=5, close=6, read=3, write=4,
 * unlink=10, _lwp_create=309, _lwp_exit=310, _lwp_wait=312.
 * S_IFIFO=0010000.  r11 holds the check id; on failure it becomes the exit
 * code.  Prints exactly "ok".  Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	pushab	fname			/* remove any stale FIFO */
	pushl	$1
	movl	sp,ap
	chmk	$10

	pushl	$0			/* mknod(fname, S_IFIFO|0600, 0) */
	pushl	$0x11b0
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$14
	jcs	fail

	/* --- 1: the worker opens the write end and blocks there --- */
	movl	$1,r11
	movab	al,ap
	movl	$0x04,uctx		/* _UC_CPU */
	movab	worker,uctx+96
	movab	wstacktop,uctx+92
	movl	$3,al			/* _lwp_create(&uctx, 0, &wlid) */
	movab	uctx,al+4
	movl	$0,al+8
	movab	wlid,al+12
	chmk	$309
	jcs	fail

	/* Give the worker time to reach its open.  With the GIL held across it
	 * this is exactly where everything stops: the worker is inside the
	 * kernel, and this loop never gets another instruction. */
	movl	$400000,r6
1:	sobgtr	r6,1b

	pushl	$0			/* open(fname, O_RDONLY) */
	pushl	$0
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,rfd

	movl	$400000,r6		/* let the worker's open return */
2:	sobgtr	r6,2b
	tstl	wopened
	jeql	fail			/* the worker got through its open */

	/* --- 2: it is one FIFO, so a byte crosses it --- */
	movl	$2,r11
	pushl	$1			/* read(rfd, rbuf, 1) */
	pushab	rbuf
	pushl	rfd
	pushl	$3
	movl	sp,ap
	chmk	$3
	jcs	fail
	cmpl	r0,$1
	jneq	fail
	cmpb	rbuf,$90		/* 'Z', what the worker wrote */
	jneq	fail

	pushl	rfd
	pushl	$1
	movl	sp,ap
	chmk	$6
	movab	al,ap
	movl	$2,al			/* _lwp_wait(wlid, 0) */
	movl	wlid,al+4
	movl	$0,al+8
	chmk	$312

	pushab	fname
	pushl	$1
	movl	sp,ap
	chmk	$10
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

fail:	pushab	fname
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* The worker opens the WRITE end, which blocks until main opens the read
	 * end, writes one byte, and exits.  Not a procedure: an LWP entry point
	 * starts executing at the address given, so no entry mask. */
worker:	movab	wal,ap
	movl	$3,wal			/* open(fname, O_WRONLY) */
	movab	fname,wal+4
	movl	$1,wal+8
	movl	$0,wal+12
	chmk	$5
	jcs	1f
	movl	r0,wfd
	movl	$1,wopened
	movl	$3,wal			/* write(wfd, zbuf, 1) */
	movl	wfd,wal+4
	movab	zbuf,wal+8
	movl	$1,wal+12
	chmk	$4
	movl	$1,wal			/* close(wfd) */
	movl	wfd,wal+4
	chmk	$6
1:	movl	$0,wal			/* _lwp_exit() */
	chmk	$310
	halt

	.data
al:	.long	0,0,0,0,0,0
wal:	.long	0,0,0,0,0,0
rfd:	.long	0
wfd:	.long	0
wlid:	.long	0
wopened: .long	0
rbuf:	.long	0
zbuf:	.byte	90,0,0,0
fname:	.byte	102,105,102,111,46,116,109,112,0	/* "fifo.tmp" */
	.byte	0
	.align	2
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
