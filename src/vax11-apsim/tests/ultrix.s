/* Ultrix-32's own system calls: uname, getdirentries, getdomainname.
 *
 * Ultrix is 4.2BSD with DEC's additions bolted on ABOVE the 4.2 numbering, so
 * apsim's `ultrix' personality is the 4.2 one plus this handful.  The numbers
 * are from the distribution's own /usr/include/syscall.h, not inferred:
 *
 *      158 uname          the System III utsname, given its own number here
 *      164 getdirentries  4.2 read directories with read(2); Ultrix added this
 *      169 getdomainname  the YP/NFS group
 *
 * They are gated on the personality because the range is not free elsewhere:
 * NetBSD numbers 151-170 for its own calls, and System V R2 reaches the same
 * IPC functionality through the multiplexed msgsys/semsys/shmsys at 49/53/52
 * rather than the individual calls Ultrix puts at 151-159.  Conflating the two
 * numbering schemes is the mistake this gate exists to prevent.
 *
 *   1  uname fills the 36-byte utsname: five 9-byte NUL-padded fields, and
 *      sysname reads ULTRIX
 *   2  getdirentries on a directory returns records, and the file just created
 *      in it is among them -- so this is the real directory, not an empty
 *      buffer that happens to return 0
 *   3  it fills *basep with the offset the read STARTED at (0 the first time),
 *      which is what a caller rewinds to
 *   4  a second call continues rather than restarting, and reports the advanced
 *      offset in *basep
 *   5  reading to the end returns 0 bytes -- EOF, not an error
 *   6  getdirentries on a NON-directory fd fails with ENOTDIR
 *   7  getdomainname returns what APSIM_DOMAIN was set to
 *   8  ...and a too-small buffer is refused with EINVAL rather than truncating
 *
 * 4.2 struct direct: d_ino(4) d_reclen(2) d_namlen(2) d_name[].
 * ENOTDIR 20, EINVAL 22.  4.2 numbering: exit=1 write=4 open=5 close=6 creat=8
 * unlink=10 mkdir=136 rmdir=137.  r11 holds the check id; on failure it becomes
 * the exit code.  Prints exactly "ok".
 * Requires APSIM_KERNEL=ultrix and APSIM_DOMAIN=apsim.test.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	jsb	cleanup

	/* --- 1: uname --- */
	movl	$1,r11
	pushab	ub
	pushl	$1
	movl	sp,ap
	chmk	$158
	jcs	fail
	cmpl	ub,$0x52544c55		/* "ULTR" */
	jneq	fail
	cmpw	ub+4,$0x5849		/* "IX" */
	jneq	fail
	cmpb	ub+8,$0			/* the 9-byte field is NUL-padded */
	jneq	fail
	tstb	ub+9			/* nodename is not empty */
	jeql	fail

	/* --- build a directory with one known file in it --- */
	pushl	$448			/* mkdir("ud.tmp", 0700) */
	pushab	dname
	pushl	$2
	movl	sp,ap
	chmk	$136
	jcs	fail
	pushl	$384			/* creat("ud.tmp/marker", 0600) */
	pushab	fpath
	pushl	$2
	movl	sp,ap
	chmk	$8
	jcs	fail
	pushl	r0
	pushl	$1
	movl	sp,ap
	chmk	$6

	pushl	$0			/* open("ud.tmp", O_RDONLY) */
	pushl	$0
	pushab	dname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,dfd

	/* --- 2/3: getdirentries returns records, basep says where it began --- */
	movl	$2,r11
	movl	$-1,basep
	pushab	basep
	pushl	$512
	pushab	dbuf
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$164
	jcs	fail
	tstl	r0
	jeql	fail			/* must have returned something */
	movl	r0,got
	jsb	findmark		/* "marker" must appear in the records */
	tstl	found
	jeql	fail

	movl	$3,r11
	tstl	basep
	jneq	fail			/* the first read started at offset 0 */

	/* --- 4: a second call continues, and reports the advanced offset --- */
	movl	$4,r11
	movl	$-1,basep
	pushab	basep
	pushl	$512
	pushab	dbuf
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$164
	jcs	fail
	cmpl	basep,got		/* began where the first read ended */
	jneq	fail

	/* --- 5: reading past the end is 0 bytes, not an error --- */
	movl	$5,r11
1:	pushab	basep
	pushl	$512
	pushab	dbuf
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$164
	jcs	fail
	tstl	r0
	jneq	1b
	pushl	dfd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 6: a non-directory fd is ENOTDIR --- */
	movl	$6,r11
	pushl	$0			/* open("ud.tmp/marker", O_RDONLY) */
	pushl	$0
	pushab	fpath
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,ffd
	pushab	basep
	pushl	$512
	pushab	dbuf
	pushl	ffd
	pushl	$4
	movl	sp,ap
	chmk	$164
	jcc	fail			/* must FAIL */
	cmpl	r0,$20			/* ENOTDIR */
	jneq	fail
	pushl	ffd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 7: getdomainname --- */
	movl	$7,r11
	pushl	$64
	pushab	dom
	pushl	$2
	movl	sp,ap
	chmk	$169
	jcs	fail
	cmpl	dom,$0x69737061		/* "apsi" -- from APSIM_DOMAIN=apsim.test */
	jneq	fail

	/* --- 8: a buffer too small to hold it is refused --- */
	movl	$8,r11
	pushl	$2
	pushab	dom
	pushl	$2
	movl	sp,ap
	chmk	$169
	jcc	fail			/* must FAIL */
	cmpl	r0,$22			/* EINVAL */
	jneq	fail

	jsb	cleanup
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

fail:	jsb	cleanup
	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* scan the returned records for "marker".  Each is
	 * d_ino(4) d_reclen(2) d_namlen(2) then the name. */
findmark:
	movl	sp,savesp
	clrl	found
	movab	dbuf,r6
	movl	got,r7
1:	tstl	r7
	jleq	2f
	movzwl	4(r6),r8		/* d_reclen */
	tstl	r8
	jeql	2f
	cmpl	8(r6),$0x6b72616d	/* "mark" */
	jneq	3f
	movl	$1,found
	jbr	2f
3:	addl2	r8,r6
	subl2	r8,r7
	jbr	1b
2:	movl	savesp,sp
	rsb

cleanup:
	movl	sp,savesp2
	pushab	fpath
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	dname
	pushl	$1
	movl	sp,ap
	chmk	$137
	movl	savesp2,sp
	rsb

	.data
al:	.long	0,0,0,0,0,0
dfd:	.long	0
ffd:	.long	0
got:	.long	0
found:	.long	0
basep:	.long	0
savesp:	.long	0
savesp2: .long	0
dname:	.byte	117,100,46,116,109,112,0		/* "ud.tmp" */
fpath:	.byte	117,100,46,116,109,112,47,109,97,114,107,101,114,0  /* "ud.tmp/marker" */
okmsg:	.byte	111,107,10
	.byte	0
	.align	2
ub:	.space	40
dom:	.space	64
dbuf:	.space	512
