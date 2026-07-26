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
 *   1  uname fills the utsname: five SYS_NMLN = 32-byte NUL-padded fields, so
 *      160 bytes -- sysname ULTRIX, a non-empty nodename, the release apsim was
 *      told to report, and machine VAX
 *
 *      Every field but the first is checked BY OFFSET on purpose.  The field
 *      width was originally coded as 9 (the System III size) instead of 32, and
 *      nothing caught it: sysname sits at offset 0 under either width, so a
 *      probe that stops after "ULTRIX" -- and a uname(1) run that prints the
 *      system name -- both pass while release, version and machine are read
 *      from the wrong place entirely.  Checking offset 0 checked the one field
 *      the bug could not reach.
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
 *   9  getsysinfo(GSI_PROG_ENV) reports A_BSD, the compatibility mode a plain
 *      a.out runs in -- 4.x's startup code asks before main() and every 4.5
 *      binary stops dead without an answer
 *  10  its return value is a COUNT, so an operation apsim has nothing to say
 *      about answers 0 ("not available on this system") and NOT an error, which
 *      is what a caller would see on hardware lacking the feature
 *  11  getmnt(STAT_MANY) reports the one filesystem apsim presents, advances
 *      *start, and answers 0 on the next call -- the walk terminates
 *  12  getmnt(STAT_ONE) on a path reports the same filesystem, and its fd_dev
 *      equals the st_dev the guest's own stat(2) gives for that path.  df(1)
 *      resolves a path argument by matching those two numbers, so they have to
 *      come out of apsim agreeing with EACH OTHER; agreeing with the host is
 *      neither necessary nor sufficient
 *  13  a buffer smaller than one fs_data, and a mode that is not one of the
 *      six, are both refused with EINVAL
 *  14  mode 0 -- the call as it stood before 3.0 added the mode argument, which
 *      2.0's df passes -- walks the table like STAT_MANY rather than being
 *      rejected as an invalid mode
 *  15  exportfs is refused with EPERM, not ENOSYS and not success.  apsim has
 *      no NFS server for a client to reach, and unlike setdomainname there is
 *      no read-back that would make a discarded call self-consistent, so
 *      reporting success would be a claim rather than a simplification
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
	movl	$0x7f7f7f7f,ub+160	/* a guard: uname must fill 160 bytes and
					 * stop, not scribble past the struct */
	pushab	ub
	pushl	$1
	movl	sp,ap
	chmk	$158
	jcs	fail
	cmpl	ub+160,$0x7f7f7f7f
	jneq	fail
	cmpl	ub,$0x52544c55		/* "ULTR" */
	jneq	fail
	cmpw	ub+4,$0x5849		/* "IX" */
	jneq	fail
	cmpb	ub+6,$0			/* ...and NUL-terminated within the field */
	jneq	fail
	tstb	ub+32			/* nodename, at 1*32, is not empty */
	jeql	fail
	cmpb	ub+31,$0		/* the field before it is NUL-padded to 32 */
	jneq	fail
	cmpw	ub+64,$0x2e34		/* release, at 2*32: "4." of "4.5" -- the
					 * default; APSIM_ULTRIX overrides it, and
					 * run.sh does not set it */
	jneq	fail
	cmpb	ub+63,$0
	jneq	fail
	cmpb	ub+96,$0x30		/* version, at 3*32: "0" */
	jneq	fail
	cmpl	ub+128,$0x00584156	/* machine, at 4*32: "VAX" + NUL */
	jneq	fail
	cmpb	ub+159,$0		/* the last field is padded, not run past */
	jneq	fail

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

	/* --- 9: getsysinfo(GSI_PROG_ENV=1) -> A_BSD (0), returning a count of 1 --- */
	movl	$9,r11
	movl	$0x5a5a5a5a,gsi		/* must be overwritten, not left alone */
	pushl	$0			/* arg */
	pushl	$0			/* start */
	pushl	$4			/* nbytes */
	pushab	gsi
	pushl	$1			/* GSI_PROG_ENV */
	pushl	$5
	movl	sp,ap
	chmk	$256
	jcs	fail
	cmpl	r0,$1			/* one item returned */
	jneq	fail
	tstl	gsi			/* A_BSD == 0, NOT A_POSIX == 2 */
	jneq	fail

	/* ...and a buffer too small for the longword is refused, not half-filled */
	movl	$0x5a5a5a5a,gsi
	pushl	$0
	pushl	$0
	pushl	$2
	pushab	gsi
	pushl	$1
	pushl	$5
	movl	sp,ap
	chmk	$256
	jcc	fail			/* must FAIL */
	cmpl	r0,$22			/* EINVAL */
	jneq	fail
	cmpl	gsi,$0x5a5a5a5a		/* and must not have touched the buffer */
	jneq	fail

	/* --- 10: an unknown operation is "no information", not an error --- */
	movl	$10,r11
	pushl	$0
	pushl	$0
	pushl	$4
	pushab	gsi
	pushl	$99			/* nothing apsim knows about */
	pushl	$5
	movl	sp,ap
	chmk	$256
	jcs	fail			/* success, carry clear... */
	tstl	r0
	jneq	fail			/* ...with a count of zero */

	/* --- 11: getmnt(STAT_MANY=2) walks, then terminates --- */
	movl	$11,r11
	clrl	mstart
	pushab	dname			/* path, ignored for _MANY */
	pushl	$2			/* STAT_MANY */
	pushl	$2560			/* one struct fs_data */
	pushab	fsd
	pushab	mstart
	pushl	$5
	movl	sp,ap
	chmk	$163
	jcs	fail
	cmpl	r0,$1			/* exactly one filesystem */
	jneq	fail
	tstl	mstart
	jeql	fail			/* *start advanced */
	cmpl	fsd+28,$0		/* btot: a filesystem with no blocks at
					 * all would mean nothing was filled in */
	jeql	fail
	cmpb	fsd+52,$0x2f		/* devname begins "/" */
	jneq	fail
	cmpw	fsd+52+1028,$0x2f	/* path is "/" + NUL */
	jneq	fail

	pushab	dname			/* the next call ends the walk */
	pushl	$2
	pushl	$2560
	pushab	fsd
	pushab	mstart
	pushl	$5
	movl	sp,ap
	chmk	$163
	jcs	fail
	tstl	r0
	jneq	fail			/* 0 == done */

	/* --- 12: getmnt(STAT_ONE=3) agrees with stat(2) about st_dev --- */
	movl	$12,r11
	pushab	sb			/* stat("ud.tmp", &sb) -- 4.2 stat=38 */
	pushab	dname
	pushl	$2
	movl	sp,ap
	chmk	$38
	jcs	fail

	clrl	mstart
	pushab	dname
	pushl	$3			/* STAT_ONE */
	pushl	$2560
	pushab	fsd
	pushab	mstart
	pushl	$5
	movl	sp,ap
	chmk	$163
	jcs	fail
	cmpl	r0,$1
	jneq	fail
	cmpw	fsd+48,sb		/* fd_dev == st_dev, both 16-bit */
	jneq	fail

	/* --- 13: a short buffer and a bad mode are both EINVAL --- */
	movl	$13,r11
	clrl	mstart
	pushab	dname
	pushl	$3
	pushl	$2559			/* one byte short of a struct fs_data */
	pushab	fsd
	pushab	mstart
	pushl	$5
	movl	sp,ap
	chmk	$163
	jcc	fail
	cmpl	r0,$22			/* EINVAL */
	jneq	fail

	pushab	dname
	pushl	$7			/* no such mode; the six are 1..6 */
	pushl	$2560
	pushab	fsd
	pushab	mstart
	pushl	$5
	movl	sp,ap
	chmk	$163
	jcc	fail
	cmpl	r0,$22
	jneq	fail

	/* --- 14: mode 0, the pre-3.0 form, is the walk --- */
	movl	$14,r11
	clrl	mstart
	clrl	fsd+28
	pushl	$0			/* path */
	pushl	$0			/* mode 0: no mode argument existed */
	pushl	$2560
	pushab	fsd
	pushab	mstart
	pushl	$5
	movl	sp,ap
	chmk	$163
	jcs	fail
	cmpl	r0,$1
	jneq	fail
	tstl	mstart
	jeql	fail			/* advanced, like _MANY */
	cmpl	fsd+28,$0
	jeql	fail			/* and actually filled in */

	/* --- 15: exportfs(168) is refused on privilege --- */
	movl	$15,r11
	pushl	$0			/* exflags */
	pushl	$0			/* rootuid */
	pushab	dname			/* name */
	pushl	$3
	movl	sp,ap
	chmk	$168
	jcc	fail			/* must FAIL... */
	cmpl	r0,$1			/* ...with EPERM, not ENOSYS(78): the call
					 * exists on Ultrix, it is not permitted */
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
ub:	.space	168		/* 160-byte utsname + a 4-byte guard */
gsi:	.long	0
mstart:	.long	0
sb:	.space	64		/* 4.2 struct stat; st_dev is the first word */
fsd:	.space	2560		/* one Ultrix struct fs_data */
dom:	.space	64
dbuf:	.space	512
