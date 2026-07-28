/* NetBSD open(2) flag translation.
 *
 * open(2) and openat(2) carried separate hand-maintained flag tables, and they
 * drifted: openat translated O_CLOEXEC/O_NOFOLLOW/O_DIRECTORY while open
 * silently dropped them.  A guest asking open(2) for O_CLOEXEC got a descriptor
 * that survived exec; O_DIRECTORY and O_NOFOLLOW never rejected anything.  Both
 * now share one personality-aware translator.
 *
 *   1  O_CLOEXEC   through open(2) sets FD_CLOEXEC (fcntl F_GETFD reports it)
 *   2  no O_CLOEXEC leaves FD_CLOEXEC clear (the flag is not set unconditionally)
 *   3  O_DIRECTORY on a plain file fails with ENOTDIR(20)
 *   4  O_DIRECTORY on a directory succeeds
 *   5  O_NOFOLLOW on a symlink fails with ELOOP(62)
 *   6  O_NOFOLLOW on a non-symlink still succeeds
 *   7  openat(2) agrees with open(2) on O_CLOEXEC (the two paths no longer drift)
 *
 * NetBSD flag values (sys/fcntl.h): O_CREAT 0x200, O_TRUNC 0x400,
 * O_NOFOLLOW 0x100, O_DIRECTORY 0x200000, O_CLOEXEC 0x400000.
 * NetBSD errnos: ENOTDIR 20, ELOOP 62.
 *
 * r11 holds the running test id; on failure it becomes the exit code.  Prints
 * exactly "ok".  Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- setup: create a scratch file, a directory and a symlink --- */
	movl	$1,r11
	pushl	$384			/* mode 0600 */
	pushl	$1538			/* O_RDWR|O_CREAT|O_TRUNC (0x602) */
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd
	pushl	fd			/* close it; reopened per test */
	pushl	$1
	movl	sp,ap
	chmk	$6

	pushl	$448			/* mkdir(dname, 0700) */
	pushab	dname
	pushl	$2
	movl	sp,ap
	chmk	$136
	jcs	fail

	pushab	lname			/* symlink(fname, lname) */
	pushab	fname
	pushl	$2
	movl	sp,ap
	chmk	$57
	jcs	fail

	/* --- 1: open(O_RDONLY|O_CLOEXEC) -> FD_CLOEXEC set --- */
	movl	$1,r11
	pushl	$0
	pushl	$0x400000		/* O_CLOEXEC */
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd
	pushl	$0			/* fcntl(fd, F_GETFD=1, 0) */
	pushl	$1
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$92
	jcs	fail
	bicl2	$0xfffffffe,r0		/* FD_CLOEXEC is bit 0 */
	tstl	r0
	jeql	fail			/* must be SET */
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 2: without O_CLOEXEC the bit stays clear --- */
	movl	$2,r11
	pushl	$0
	pushl	$0			/* O_RDONLY */
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd
	pushl	$0
	pushl	$1
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$92
	jcs	fail
	bicl2	$0xfffffffe,r0
	tstl	r0
	jneq	fail			/* must be CLEAR */
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 3: O_DIRECTORY on a plain file -> ENOTDIR(20) --- */
	movl	$3,r11
	pushl	$0
	pushl	$0x200000		/* O_DIRECTORY */
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcc	fail			/* must FAIL */
	cmpl	r0,$20			/* ENOTDIR */
	jneq	fail

	/* --- 4: O_DIRECTORY on a directory -> succeeds --- */
	movl	$4,r11
	pushl	$0
	pushl	$0x200000
	pushab	dname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 5: O_NOFOLLOW on a symlink -> ELOOP(62) --- */
	movl	$5,r11
	pushl	$0
	pushl	$0x100			/* O_NOFOLLOW */
	pushab	lname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcc	fail			/* must FAIL */
	cmpl	r0,$62			/* ELOOP */
	jneq	fail

	/* --- 6: O_NOFOLLOW on a real file -> succeeds --- */
	movl	$6,r11
	pushl	$0
	pushl	$0x100
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 7: openat(2) agrees with open(2) on O_CLOEXEC --- */
	movl	$7,r11
	pushl	$0			/* mode */
	pushl	$0x400000		/* O_CLOEXEC */
	pushab	fname
	pushl	$-100			/* AT_FDCWD */
	pushl	$4
	movl	sp,ap
	chmk	$468
	jcs	fail
	movl	r0,fd
	pushl	$0
	pushl	$1
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$92
	jcs	fail
	bicl2	$0xfffffffe,r0
	tstl	r0
	jeql	fail			/* must be SET, same as open(2) */
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	clrl	r11			/* success */
	jbr	cleanup

fail:	addl2	$0,r11			/* keep the failing id */
cleanup:
	pushab	lname			/* unlink(lname) */
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	fname			/* unlink(fname) */
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	dname			/* rmdir(dname) */
	pushl	$1
	movl	sp,ap
	chmk	$137

	tstl	r11
	jneq	out			/* a test failed: exit with its id */

	pushl	$3			/* write(1,"ok\n",3) */
	pushab	okmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4

out:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0
fd:	.long	0
fname:	.byte	111,102,108,103,46,116,109,112		/* "oflg.tmp" */
	.byte	0
dname:	.byte	111,102,108,103,100,46,116,109,112	/* "oflgd.tmp" */
	.byte	0
lname:	.byte	111,102,108,103,108,46,116,109,112	/* "oflgl.tmp" */
	.byte	0
okmsg:	.byte	111,107,10
	.byte	0
