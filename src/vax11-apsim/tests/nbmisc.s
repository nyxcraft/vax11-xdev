/* Syscalls the personalities define that apsim used to leave silent.
 *
 * Argument layouts here are not inferred from the names: they are read from
 * the NetBSD sets' own <sys/syscallargs.h>, which is the only reason mknodat
 * and posix_fallocate are right.  Both carry an `int PAD' before a quadword
 * argument, so dev and pos start one slot later than the prototype suggests,
 * and reading them a slot early yields a plausible wrong number rather than
 * an error -- posix_fallocate with a length of zero, mknodat with a device
 * built from the mode.  preadv and pwritev have the same PAD before offset.
 *
 *   1  sbrk(69) returns the OLD break -- that is what makes it an allocator,
 *      the caller gets the base of what it just asked for -- and moves it
 *   2  mincore(78) reports mapped pages resident, and ENOMEM for a range that
 *      is not mapped at all, which is the half of the call worth having
 *   3  uuidgen(355) sets version 4 and the RFC 4122 variant bits; without
 *      those it is returning sixteen random bytes, not a UUID
 *   4  pwritev(290) out and preadv(289) back from the same offset
 *   5  dup3(454) gives a working descriptor at the number asked for
 *   6  posix_fallocate(479) reports its error DIRECTLY, not through errno
 *   7  mkfifo(132) makes a FIFO that unlink can remove
 *   8  the privileged group answers EPERM, not ENOSYS: the calls exist, they
 *      are simply not for an unprivileged guest
 *   9  __sigpending14(292) fills NetBSD's four-word sigset_t
 *
 * Requires VAX11_UNIVERSE=netbsd.  r11 holds the check id; on failure it becomes
 * the exit code.  Prints exactly "ok".
 */
	.text
	.globl	_main
_main:	.word	0
	movab	al,ap

	/* Leftovers from an interrupted earlier run would make mkfifo fail with
	 * EEXIST and blame check 7 for it, so clear them first.  Both unlinks
	 * are best effort: not existing is the normal case. */
	movl	$1,al
	movab	fname,al+4
	chmk	$10
	movl	$1,al
	movab	pname,al+4
	chmk	$10

	/* --- 1: sbrk(0) reports the break; sbrk(4096) returns the OLD one --- */
	movl	$1,r11
	movl	$1,al
	movl	$0,al+4
	chmk	$69
	jcs	fail
	movl	r0,r6			/* the break before */
	movl	$1,al
	movl	$4096,al+4
	chmk	$69
	jcs	fail
	cmpl	r0,r6			/* must return the OLD break */
	jneq	fail
	movl	$1,al
	movl	$0,al+4
	chmk	$69
	jcs	fail
	subl3	r6,r0,r7
	cmpl	r7,$4096		/* ...and it must have moved by 4096 */
	jneq	fail

	/* --- 2: mincore says mapped pages are resident, unmapped ones ENOMEM --- */
	movl	$2,r11
	movl	$3,al
	movab	al,al+4			/* an address certainly below the break */
	movl	$512,al+8
	movab	mvec,al+12
	chmk	$78
	jcs	fail
	cmpb	mvec,$1
	jneq	fail
	movl	$3,al
	movl	$0x40000000,al+4	/* between the break and the stack */
	movl	$512,al+8
	movab	mvec,al+12
	chmk	$78
	jcc	fail
	cmpl	r0,$12			/* ENOMEM */
	jneq	fail

	/* --- 3: uuidgen sets the version and variant bits, not just randomness --- */
	movl	$3,r11
	movl	$2,al
	movab	uu,al+4
	movl	$1,al+8
	chmk	$355
	jcs	fail
	movzbl	uu+6,r7
	bicl2	$0x0f,r7
	cmpl	r7,$0x40		/* version 4 in the top nibble */
	jneq	fail
	movzbl	uu+8,r7
	bicl2	$0x3f,r7
	cmpl	r7,$0x80		/* RFC 4122 variant */
	jneq	fail

	/* --- 4: pwritev out, preadv back --- */
	movl	$4,r11
	movl	$3,al			/* open("nb.tmp", O_RDWR|O_CREAT|O_TRUNC, 0600) */
	movab	fname,al+4
	movl	$0x602,al+8
	movl	$384,al+12
	chmk	$5
	jcs	fail
	movl	r0,fd

	movab	wbuf,iov		/* iov[0] = {wbuf, 4} */
	movl	$4,iov+4
	movl	$0x44434241,wbuf	/* "ABCD" */
	movl	$6,al			/* pwritev(fd, iov, 1, PAD, off=8) */
	movl	fd,al+4
	movab	iov,al+8
	movl	$1,al+12
	movl	$0,al+16
	movl	$8,al+20
	movl	$0,al+24
	chmk	$290
	jcs	fail
	cmpl	r0,$4
	jneq	fail

	movab	rbuf2,iov		/* read it back from the same offset */
	movl	$4,iov+4
	clrl	rbuf2
	movl	$6,al
	movl	fd,al+4
	movab	iov,al+8
	movl	$1,al+12
	movl	$0,al+16
	movl	$8,al+20
	movl	$0,al+24
	chmk	$289
	jcs	fail
	cmpl	r0,$4
	jneq	fail
	cmpl	rbuf2,$0x44434241
	jneq	fail

	/* --- 5: dup3 gives a working descriptor --- */
	movl	$5,r11
	movl	$3,al			/* dup3(fd, 7, 0) */
	movl	fd,al+4
	movl	$7,al+8
	movl	$0,al+12
	chmk	$454
	jcs	fail
	cmpl	r0,$7
	jneq	fail

	/* --- 6: posix_fallocate returns the error DIRECTLY, 0 on success --- */
	movl	$6,r11
	movl	$6,al			/* (fd, PAD, off_t pos, off_t len) */
	movl	fd,al+4
	movl	$0,al+8			/* PAD */
	movl	$0,al+12		/* pos low */
	movl	$0,al+16		/* pos high */
	movl	$4096,al+20		/* len low */
	movl	$0,al+24		/* len high */
	chmk	$479
	jcs	fail
	tstl	r0
	jneq	fail

	/* --- 7: mkfifo, then unlink it --- */
	movl	$7,r11
	movl	$2,al
	movab	pname,al+4
	movl	$384,al+8
	chmk	$132
	jcs	fail
	movl	$1,al
	movab	pname,al+4
	chmk	$10
	jcs	fail

	/* --- 8: the privileged group answers EPERM, not ENOSYS --- */
	movl	$8,r11
	movl	$1,al			/* reboot(0) */
	movl	$0,al+4
	chmk	$55
	jcc	fail
	cmpl	r0,$1			/* EPERM */
	jneq	fail
	movl	$2,al			/* mlock(0,0) */
	movl	$0,al+4
	movl	$0,al+8
	chmk	$203
	jcc	fail
	cmpl	r0,$1
	jneq	fail

	/* --- 9: __sigpending14 into the four-word set --- */
	movl	$9,r11
	movl	$1,al
	movab	sset,al+4
	chmk	$292
	jcs	fail

	movl	$1,al			/* close(fd) */
	movl	fd,al+4
	chmk	$6
	movl	$1,al			/* unlink("nb.tmp") */
	movab	fname,al+4
	chmk	$10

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
fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
	.data
al:	.long	0,0,0,0,0,0,0,0
fd:	.long	0
iov:	.long	0,0
wbuf:	.long	0
rbuf2:	.long	0
mvec:	.long	0
uu:	.space	16
sset:	.long	0,0,0,0
fname:	.byte	110,98,46,116,109,112,0
pname:	.byte	110,98,46,102,105,102,111,0
okmsg:	.byte	111,107,10
