/* errno translation on the way back to the guest.
 *
 * Linux and NetBSD agree on 1..34 and diverge above it, so every failing
 * syscall needs its errno mapped or the guest acts on a different error than
 * the one that happened.  Each case below triggers a real failure whose number
 * DIFFERS between the two, so passing the host value through unchanged is
 * visible:
 *
 *   1  EAGAIN       linux 11 -> netbsd 35   (empty non-blocking pipe)
 *   2  ENOTEMPTY    linux 39 -> netbsd 66   (rmdir of a directory with a file)
 *   3  ELOOP        linux 40 -> netbsd 62   (a symlink pointing at itself)
 *
 * A fourth case pins the direction that is easy to get backwards: ENOENT is 2
 * on both, so it must come through UNCHANGED rather than be mapped to something.
 *
 * pipe2=453, read=3, mkdir=136, rmdir=137, open=5, symlink=57, unlink=10.
 * r11 holds the check id; on failure it becomes the exit code.  Prints "ok".
 * Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 1: EAGAIN from a non-blocking read on an empty pipe --- */
	movl	$1,r11
	pushl	$4			/* O_NONBLOCK */
	pushab	fds
	pushl	$2
	movl	sp,ap
	chmk	$453			/* pipe2 */
	jcs	fail

	pushl	$1
	pushab	rbuf
	pushl	fds			/* read end, nothing written */
	pushl	$3
	movl	sp,ap
	chmk	$3			/* read */
	jcc	fail			/* must fail */
	cmpl	r0,$35			/* NetBSD EAGAIN, not the host's 11 */
	jneq	fail

	/* --- 2: ENOTEMPTY from rmdir of a directory that has a file in it --- */
	movl	$2,r11
	pushab	dfile			/* clean up any leftovers first */
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	dname
	pushl	$1
	movl	sp,ap
	chmk	$137

	pushl	$448			/* mkdir(dname, 0700) */
	pushab	dname
	pushl	$2
	movl	sp,ap
	chmk	$136
	jcs	fail

	pushl	$384			/* open(dfile, O_WRONLY|O_CREAT, 0600) */
	pushl	$0x201
	pushab	dfile
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	pushl	r0
	pushl	$1
	movl	sp,ap
	chmk	$6			/* close */

	pushab	dname			/* rmdir: the directory is not empty */
	pushl	$1
	movl	sp,ap
	chmk	$137
	jcc	fail			/* must fail */
	cmpl	r0,$66			/* NetBSD ENOTEMPTY, not the host's 39 */
	jneq	fail

	pushab	dfile
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	dname
	pushl	$1
	movl	sp,ap
	chmk	$137

	/* --- 3: ELOOP from a symlink that points at itself --- */
	movl	$3,r11
	pushab	lname
	pushl	$1
	movl	sp,ap
	chmk	$10			/* remove any stale link */

	pushab	lname			/* symlink(lname, lname) */
	pushab	lname
	pushl	$2
	movl	sp,ap
	chmk	$57
	jcs	fail

	pushl	$0			/* open(lname, O_RDONLY) */
	pushl	$0
	pushab	lname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcc	fail			/* must fail */
	cmpl	r0,$62			/* NetBSD ELOOP, not the host's 40 */
	jneq	fail

	pushab	lname
	pushl	$1
	movl	sp,ap
	chmk	$10

	/* --- 4: a shared number must NOT be remapped: ENOENT is 2 on both --- */
	movl	$4,r11
	pushl	$0
	pushl	$0
	pushab	nofile
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcc	fail
	cmpl	r0,$2			/* ENOENT, unchanged */
	jneq	fail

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

fail:	pushab	dfile			/* best-effort cleanup on the way out */
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	dname
	pushl	$1
	movl	sp,ap
	chmk	$137
	pushab	lname
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0
fds:	.long	0,0
rbuf:	.long	0
dname:	.byte	101,100,46,116,109,112,0			/* "ed.tmp" */
dfile:	.byte	101,100,46,116,109,112,47,102,0			/* "ed.tmp/f" */
lname:	.byte	101,108,46,116,109,112,0			/* "el.tmp" */
nofile:	.byte	101,110,111,46,116,109,112,0			/* "eno.tmp" */
okmsg:	.byte	111,107,10
	.byte	0
