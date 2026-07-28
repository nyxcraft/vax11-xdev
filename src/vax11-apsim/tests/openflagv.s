/* System III / System V R2 open(2) flag values.
 *
 * SysV puts O_CREAT/O_TRUNC/O_EXCL at 0400/01000/02000 -- one bit BELOW their
 * 4.xBSD namesakes (FCREAT 01000 / FTRUNC 02000 / FEXCL 04000).  apsim used one
 * BSD-valued table for every non-NetBSD guest, so under VAX11_UNIVERSE=svr2 a
 * SysV O_CREAT (0400) matched nothing and was dropped: creating a file through
 * open(2) failed with ENOENT, and a SysV O_TRUNC (01000) was misread as O_CREAT.
 *
 *   1  open(O_WRONLY|O_CREAT, 0600) creates a file that did not exist
 *   2  writing then reopening with O_TRUNC (01000) empties it
 *   3  O_CREAT|O_EXCL (0400|02000) on the existing file fails with EEXIST(17)
 *
 * r11 holds the running test id; on failure it becomes the exit code.  Prints
 * exactly "ok".  Requires VAX11_UNIVERSE=svr2.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	pushab	fname			/* start clean: unlink, ignoring failure */
	pushl	$1
	movl	sp,ap
	chmk	$10

	/* --- 1: O_WRONLY|O_CREAT (1|0400 = 0401) creates the file --- */
	movl	$1,r11
	pushl	$384			/* mode 0600 */
	pushl	$0401			/* O_WRONLY|O_CREAT (SysV values) */
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd

	pushl	$4			/* write(fd,"ABCD",4) */
	pushab	wbuf
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$4
	jcs	fail
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 2: reopen with O_TRUNC (01000) -> length becomes 0 --- */
	movl	$2,r11
	pushl	$384
	pushl	$01001			/* O_WRONLY|O_TRUNC (SysV) */
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd
	pushl	$2			/* lseek(fd,0,SEEK_END) -> 0 if truncated */
	pushl	$0
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$19
	jcs	fail
	tstl	r0
	jneq	fail			/* file must be empty */
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 3: O_CREAT|O_EXCL on the existing file -> EEXIST(17) --- */
	movl	$3,r11
	pushl	$384
	pushl	$02401			/* O_WRONLY|O_CREAT|O_EXCL (SysV) */
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcc	fail			/* must FAIL */
	cmpl	r0,$17			/* EEXIST */
	jneq	fail

	clrl	r11
	jbr	cleanup

fail:	nop
cleanup:
	pushab	fname
	pushl	$1
	movl	sp,ap
	chmk	$10

	tstl	r11
	jneq	out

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
wbuf:	.byte	65,66,67,68
	.byte	0
fname:	.byte	111,102,118,46,116,109,112		/* "ofv.tmp" */
	.byte	0
okmsg:	.byte	111,107,10
	.byte	0
