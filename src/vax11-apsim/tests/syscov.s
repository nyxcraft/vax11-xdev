/* syscov.s -- broad SYSCALL-coverage probe for the vax11-apsim VAX emulator.
 *
 * Exercises a spread of NetBSD/BSD syscalls and SELF-CHECKS each with an
 * independent invariant (round-trip data, remembered previous value, ...),
 * not merely "returned without error".  Prints exactly "ok" and exits 0 on
 * full success; on any failure exits with the failing test id (r11).
 *
 * chmk convention (ground truth: tests/lwp.s + apsim_core.c chmk / do_syscall):
 *   AP points at an arg-list block whose FIRST longword is the arg count and
 *   the following longwords are the args.  do_syscall reads args from AP+4.
 *   We set AP once with `movab al,ap` and rebuild `al` per call:
 *       movl  $N,al          ; arg count
 *       movl  a0,al+4        ; arg0   (AP+4)
 *       movl  a1,al+8        ; arg1   (AP+8)
 *       ...
 *       chmk  $SYS
 *   On error the emulator sets carry (C) and puts the guest errno in R0
 *   -> `jcs fail`.  On success C is clear, R0=return, R1=second return.
 *
 * Registers r6/r7/r8 hold fds across syscalls (chmk touches only R0/R1/CC).
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ---- 1: getpid -> pid > 0 -------------------------------------- */
	movl	$1,r11
	movl	$0,al			/* getpid: no args */
	chmk	$20
	jcs	fail
	tstl	r0			/* chmk sets only carry -- set N/Z ourselves */
	jleq	fail			/* pid must be strictly positive */

	/* ---- 2: getuid -> R0(real)==R1(effective) in this emulator ----- */
	movl	$2,r11
	movl	$0,al
	chmk	$24
	jcs	fail
	cmpl	r0,r1			/* real uid == effective uid */
	jneq	fail

	/* ---- 3: getgid -> R0(real)==R1(effective) --------------------- */
	movl	$3,r11
	movl	$0,al
	chmk	$47
	jcs	fail
	cmpl	r0,r1
	jneq	fail

	/* ---- 4: umask -- verify the returned PREVIOUS mask ------------- */
	movl	$4,r11
	movl	$1,al
	movl	$0x17,al+4		/* umask(0027) -> old mask (discard) */
	chmk	$60
	jcs	fail
	movl	$1,al
	movl	$0x12,al+4		/* umask(0022) -> must return 0027 */
	chmk	$60
	jcs	fail
	cmpl	r0,$0x17		/* previous mask == the 0027 we set */
	jneq	fail

	/* ---- 5: open scratch file (RDWR|CREAT|TRUNC, 0644) ------------- */
	movl	$5,r11
	movl	$3,al
	movab	path,al+4		/* "/tmp/apsim_syscov" */
	movl	$0x602,al+8		/* RDWR(2)|FCREAT(01000)|FTRUNC(02000) */
	movl	$0x1a4,al+12		/* mode 0644 */
	chmk	$5
	jcs	fail
	movl	r0,r6			/* r6 = scratch fd */

	/* ---- 6: write 8 known bytes ----------------------------------- */
	movl	$6,r11
	movl	$3,al
	movl	r6,al+4
	movab	wdata,al+8
	movl	$8,al+12
	chmk	$4
	jcs	fail
	cmpl	r0,$8			/* wrote all 8 bytes */
	jneq	fail

	/* ---- 7: lseek back to 0 (SEEK_SET) ---------------------------- */
	movl	$7,r11
	movl	$3,al
	movl	r6,al+4
	movl	$0,al+8			/* offset 0 */
	movl	$0,al+12		/* whence 0 = SEEK_SET */
	chmk	$19
	jcs	fail
	tstl	r0			/* new offset must be 0 */
	jneq	fail

	/* ---- 8: read the 8 bytes back and COMPARE --------------------- */
	movl	$8,r11
	movl	$3,al
	movl	r6,al+4
	movab	rbuf,al+8
	movl	$8,al+12
	chmk	$3
	jcs	fail
	cmpl	r0,$8			/* read all 8 back */
	jneq	fail
	cmpl	rbuf,wdata		/* first longword matches */
	jneq	fail
	cmpl	rbuf+4,wdata+4		/* second longword matches */
	jneq	fail

	/* ---- 9: close ------------------------------------------------- */
	movl	$9,r11
	movl	$1,al
	movl	r6,al+4
	chmk	$6
	jcs	fail

	/* ---- 10: dup -- write via the dup, read via original --------- */
	/* re-open a scratch file for the dup/dup2 tests */
	movl	$10,r11
	movl	$3,al
	movab	path2,al+4		/* "/tmp/apsim_syscov_dup" */
	movl	$0x602,al+8
	movl	$0x1a4,al+12
	chmk	$5
	jcs	fail
	movl	r0,r6			/* r6 = original fd */

	movl	$3,al			/* dup(r6): syscall 41, arg0 has no 0100 bit */
	movl	r6,al+4
	chmk	$41
	jcs	fail
	movl	r0,r7			/* r7 = dup fd */
	cmpl	r7,r6			/* dup must yield a fresh descriptor */
	jeql	fail

	movl	$3,al			/* write(dupfd, dupw, 4) */
	movl	r7,al+4
	movab	dupw,al+8
	movl	$4,al+12
	chmk	$4
	jcs	fail
	cmpl	r0,$4
	jneq	fail

	movl	$3,al			/* lseek(orig, 0, SEEK_SET) -- shared offset */
	movl	r6,al+4
	movl	$0,al+8
	movl	$0,al+12
	chmk	$19
	jcs	fail

	movl	$3,al			/* read(orig, dupr, 4) */
	movl	r6,al+4
	movab	dupr,al+8
	movl	$4,al+12
	chmk	$3
	jcs	fail
	cmpl	r0,$4
	jneq	fail
	cmpl	dupr,dupw		/* bytes written via dup seen via original */
	jneq	fail

	/* ---- 11: dup2 -- force fd 9, write via it, read via original -- */
	movl	$11,r11
	movl	$3,al			/* dup2(orig, 9): syscall 90 */
	movl	r6,al+4
	movl	$9,al+8
	chmk	$90
	jcs	fail
	cmpl	r0,$9			/* dup2 returns the requested newfd */
	jneq	fail
	movl	r0,r8			/* r8 = fd 9 */

	movl	$3,al			/* lseek(fd9, 0, SEEK_SET) */
	movl	r8,al+4
	movl	$0,al+8
	movl	$0,al+12
	chmk	$19
	jcs	fail

	movl	$3,al			/* write(fd9, d2w, 4) */
	movl	r8,al+4
	movab	d2w,al+8
	movl	$4,al+12
	chmk	$4
	jcs	fail
	cmpl	r0,$4
	jneq	fail

	movl	$3,al			/* lseek(orig, 0, SEEK_SET) */
	movl	r6,al+4
	movl	$0,al+8
	movl	$0,al+12
	chmk	$19
	jcs	fail

	movl	$3,al			/* read(orig, d2r, 4) */
	movl	r6,al+4
	movab	d2r,al+8
	movl	$4,al+12
	chmk	$3
	jcs	fail
	cmpl	r0,$4
	jneq	fail
	cmpl	d2r,d2w			/* bytes via dup2 target seen via original */
	jneq	fail

	movl	$1,al			/* close(fd9) */
	movl	r8,al+4
	chmk	$6
	jcs	fail
	movl	$1,al			/* close(orig) */
	movl	r6,al+4
	chmk	$6
	jcs	fail

	/* ---- 12: pipe -- write one end, read the other, COMPARE ------- */
	movl	$12,r11
	movl	$0,al			/* pipe(): R0=readfd, R1=writefd */
	chmk	$42
	jcs	fail
	movl	r0,r7			/* r7 = read end */
	movl	r1,r8			/* r8 = write end */

	movl	$3,al			/* write(writefd, pdata, 4) */
	movl	r8,al+4
	movab	pdata,al+8
	movl	$4,al+12
	chmk	$4
	jcs	fail
	cmpl	r0,$4
	jneq	fail

	movl	$3,al			/* read(readfd, pbuf, 4) */
	movl	r7,al+4
	movab	pbuf,al+8
	movl	$4,al+12
	chmk	$3
	jcs	fail
	cmpl	r0,$4
	jneq	fail
	cmpl	pbuf,pdata		/* pipe round-trip bytes match */
	jneq	fail

	movl	$1,al			/* close(readfd) */
	movl	r7,al+4
	chmk	$6
	jcs	fail
	movl	$1,al			/* close(writefd) */
	movl	r8,al+4
	chmk	$6
	jcs	fail

	/* ---- 13: gettimeofday -- success, seconds past a sanity floor -- */
	movl	$13,r11
	movl	$2,al
	movab	tv,al+4			/* &timeval */
	movl	$0,al+8			/* tzp = NULL */
	chmk	$116
	jcs	fail
	tstl	r0			/* returns 0 on success */
	jneq	fail
	cmpl	tv,$0x3b9aca00		/* tv_sec > 1e9 (year 2001 floor) */
	jleq	fail

	/* ---- 14: vadvise(72) is accepted ------------------------------
	 * 4.2BSD's paging hint.  It is advice, so "accepted and ignored" is
	 * the whole of a correct implementation -- but it must be ACCEPTED,
	 * not refused: Ultrix 1.0's fp(1) calls it before doing anything, and
	 * an ENOSYS there was the single miss across that release's 217
	 * binaries.  VA_ANOM = 1; any param is equally advisory.
	 */
	movl	$14,r11
	movl	$1,al
	movl	$1,al+4			/* VA_ANOM */
	chmk	$72
	jcs	fail
	tstl	r0
	jneq	fail

	movl	$1,al			/* VA_NORM, the other direction */
	movl	$0,al+4
	chmk	$72
	jcs	fail

	/* ---- cleanup: unlink both scratch files (best effort) --------- */
	movl	$1,al
	movab	path,al+4
	chmk	$10
	movl	$1,al
	movab	path2,al+4
	chmk	$10

	/* ---- success: write "ok\n" and exit 0 ------------------------- */
	movl	$3,al			/* write(1, "ok\n", 3) */
	movl	$1,al+4
	movab	okmsg,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex

fail:	movl	r11,r0			/* exit code = failing test id */
ex:	movl	$1,al			/* exit(r0) */
	movl	r0,al+4
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0,0,0,0		/* arg-list block: count + up to 7 args */
tv:	.long	0,0			/* gettimeofday timeval */
wdata:	.long	0x44434241,0x48474645	/* "ABCDEFGH" */
rbuf:	.long	0,0
dupw:	.long	0x31305a5a		/* dup write marker */
dupr:	.long	0
d2w:	.long	0x33324159		/* dup2 write marker */
d2r:	.long	0
pdata:	.long	0x21214f4b		/* pipe marker "KO!!" */
pbuf:	.long	0
okmsg:	.byte	111,107,10		/* "ok\n" */
	.byte	0
	/* "/tmp/apsim_syscov" */
path:	.byte	47,116,109,112,47,97,112,115,105,109,95,115,121,115,99,111,118
	.byte	0
	/* "/tmp/apsim_syscov_dup" */
path2:	.byte	47,116,109,112,47,97,112,115,105,109,95,115,121,115,99,111,118,95,100,117,112
	.byte	0
