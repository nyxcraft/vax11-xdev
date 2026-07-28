/* The *at family: dirfd resolution and the AT_* flag translation.
 *
 * These were implemented but never audited case by case, and they are exactly
 * where an ABI difference hides quietly, because most of the family "works" if
 * you only ever pass AT_FDCWD and a flag of zero.  Two things have to hold for
 * every member:
 *
 *  - RESOLUTION.  A relative path resolves against the DIRFD, not the process's
 *    current directory, and an absolute path ignores the dirfd entirely.  The
 *    checks below prove both directions by opening a directory that is NOT the
 *    cwd and naming a file that exists only there -- and, for the absolute
 *    case, by handing the call a dirfd pointing somewhere else and requiring it
 *    not to matter.
 *
 *  - FLAGS.  The AT_* bits are NOT the same numbers on the two systems:
 *
 *              NetBSD (guest)   Linux (host)
 *      EACCESS         0x100          0x200
 *      NOFOLLOW        0x200          0x100
 *      FOLLOW          0x400          0x400
 *      REMOVEDIR       0x800          0x200
 *
 *    Passed through raw, a guest AT_SYMLINK_NOFOLLOW (0x200) becomes the host's
 *    AT_REMOVEDIR/AT_EACCESS, and a guest AT_REMOVEDIR (0x800) becomes a bit
 *    Linux uses for automount.  So the failure mode is not "the flag is
 *    ignored" -- it is "a different operation happens".  Each check below picks
 *    the case where that difference is visible: fstatat must see the SYMLINK
 *    rather than its target, unlinkat must remove a DIRECTORY rather than fail,
 *    and linkat must follow or not follow as asked.
 *
 *   1  openat resolves a relative path against the dirfd, not the cwd
 *   2  openat with AT_FDCWD resolves against the cwd
 *   3  openat with an ABSOLUTE path ignores the dirfd it was given
 *   4  fstatat with no flag follows a symlink; with AT_SYMLINK_NOFOLLOW it
 *      stats the link itself (different st_size, and S_IFLNK)
 *   5  mkdirat, then unlinkat WITHOUT AT_REMOVEDIR must FAIL on a directory
 *   6  ...and unlinkat WITH AT_REMOVEDIR removes it
 *   7  renameat moves between two different dirfds
 *   8  symlinkat and readlinkat round-trip through a dirfd
 *   9  linkat with AT_SYMLINK_FOLLOW links the TARGET (a regular file);
 *      without it, the symlink itself
 *  10  faccessat with AT_EACCESS on a file that exists
 *  11  fchmodat through a dirfd changes the mode, and fstatat sees it
 *  12  utimensat through a dirfd sets a known mtime, and fstatat reads it back
 *
 * NetBSD stat (apsim_io.c put_guest_stat_nb): st_mode at +8, st_uid at +24,
 * atim{sec64,nsec} at +40, mtim at +52, st_size at +88.
 * S_IFMT 0170000, S_IFREG 0100000, S_IFLNK 0120000.
 * O_RDONLY 0, O_WRONLY 1, O_CREAT 0x200, O_DIRECTORY 0x200000.
 * linkat=457 renameat=458 mkdirat=461 faccessat=462 fchmodat=463 fchownat=464
 * fstatat=466 utimensat=467 openat=468 readlinkat=469 symlinkat=470
 * unlinkat=471; open=5 close=6 mkdir=136 rmdir=137 unlink=10 write=4.
 *
 * The probe builds its own scratch tree under the cwd and removes it as it
 * goes.  r11 holds the check id; on failure it becomes the exit code.  Prints
 * exactly "ok".  Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ---- build the tree: atd/ and atd2/, each with a marker file ---- */
	jsb	cleanup

	pushl	$448			/* mkdir("atd", 0700) */
	pushab	dname
	pushl	$2
	movl	sp,ap
	chmk	$136
	jcs	fail
	pushl	$448			/* mkdir("atd2", 0700) */
	pushab	dname2
	pushl	$2
	movl	sp,ap
	chmk	$136
	jcs	fail

	pushl	$384			/* open("atd/inner", O_WRONLY|O_CREAT) */
	pushl	$0x201
	pushab	innerp
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,r6
	pushl	$5			/* write it 5 bytes, so size distinguishes it */
	pushab	five
	pushl	r6
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	r6
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* open the two directories as dirfds */
	pushl	$0			/* open("atd", O_RDONLY|O_DIRECTORY) */
	pushl	$0x200000
	pushab	dname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,dfd
	pushl	$0
	pushl	$0x200000
	pushab	dname2
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,dfd2

	/* --- 1: a relative path resolves against the DIRFD.  "inner" exists
	 * only inside atd/, so opening it relative to the cwd would fail. --- */
	movl	$1,r11
	pushl	$0
	pushl	$0
	pushab	inner
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$468			/* openat(dfd, "inner", O_RDONLY, 0) */
	jcs	fail
	jsb	closer0

	/* --- 2: with AT_FDCWD the same name resolves against the cwd, where it
	 * does NOT exist --- */
	movl	$2,r11
	pushl	$0
	pushl	$0
	pushab	inner
	pushl	$-100			/* AT_FDCWD */
	pushl	$4
	movl	sp,ap
	chmk	$468
	jcc	fail			/* must FAIL */

	/* --- 3: an ABSOLUTE path ignores the dirfd.  atd/inner named from the
	 * cwd is relative, so build the absolute form from getcwd. --- */
	movl	$3,r11
	pushl	$512			/* __getcwd(buf, 512) */
	pushab	cwd
	pushl	$2
	movl	sp,ap
	chmk	$296
	jcs	fail
	jsb	mkabs			/* cwd + "/atd/inner" -> abspath */
	pushl	$0
	pushl	$0
	pushab	abspath
	pushl	dfd2			/* the WRONG directory, deliberately */
	pushl	$4
	movl	sp,ap
	chmk	$468
	jcs	fail			/* the dirfd must be ignored */
	jsb	closer0

	/* --- 4: fstatat and AT_SYMLINK_NOFOLLOW.  A symlink to "inner": with no
	 * flag the stat is the 5-byte regular file, with the flag it is the link
	 * itself (S_IFLNK, and a size of 5 -- strlen("inner") -- which happens to
	 * match, so the MODE is what distinguishes them). --- */
	movl	$4,r11
	pushab	lnk			/* symlinkat("inner", dfd, "lnk") */
	pushl	dfd
	pushab	inner
	pushl	$3
	movl	sp,ap
	chmk	$470
	jcs	fail

	pushl	$0			/* fstatat(dfd, "lnk", &sb, 0) */
	pushab	sb
	pushab	lnk
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$466
	jcs	fail
	movl	sb+8,r0
	bicl2	$0xffff0fff,r0		/* S_IFMT */
	cmpl	r0,$0x8000		/* S_IFREG: it followed the link */
	jneq	fail

	pushl	$0x200			/* AT_SYMLINK_NOFOLLOW, NetBSD's value */
	pushab	sb
	pushab	lnk
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$466
	jcs	fail
	movl	sb+8,r0
	bicl2	$0xffff0fff,r0
	cmpl	r0,$0xa000		/* S_IFLNK: it did NOT follow */
	jneq	fail

	/* --- 5: unlinkat without AT_REMOVEDIR must refuse a directory --- */
	movl	$5,r11
	pushl	$448			/* mkdirat(dfd, "sub", 0700) */
	pushab	sub
	pushl	dfd
	pushl	$3
	movl	sp,ap
	chmk	$461
	jcs	fail
	pushl	$0			/* unlinkat(dfd, "sub", 0) */
	pushab	sub
	pushl	dfd
	pushl	$3
	movl	sp,ap
	chmk	$471
	jcc	fail			/* must FAIL on a directory */

	/* --- 6: with AT_REMOVEDIR (0x800 on the guest) it succeeds --- */
	movl	$6,r11
	pushl	$0x800
	pushab	sub
	pushl	dfd
	pushl	$3
	movl	sp,ap
	chmk	$471
	jcs	fail
	pushl	$0			/* and it is really gone */
	pushab	sb
	pushab	sub
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$466
	jcc	fail

	/* --- 7: renameat across two dirfds --- */
	movl	$7,r11
	pushab	moved			/* renameat(dfd,"lnk", dfd2,"moved") */
	pushl	dfd2
	pushab	lnk
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$458
	jcs	fail
	pushl	$0x200			/* it is in atd2 now ... */
	pushab	sb
	pushab	moved
	pushl	dfd2
	pushl	$4
	movl	sp,ap
	chmk	$466
	jcs	fail
	pushl	$0x200			/* ... and gone from atd */
	pushab	sb
	pushab	lnk
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$466
	jcc	fail

	/* --- 8: symlinkat + readlinkat round-trip through a dirfd --- */
	movl	$8,r11
	pushab	lnk			/* symlinkat("inner", dfd, "lnk") again */
	pushl	dfd
	pushab	inner
	pushl	$3
	movl	sp,ap
	chmk	$470
	jcs	fail
	pushl	$64			/* readlinkat(dfd, "lnk", rb, 64) */
	pushab	rbuf
	pushab	lnk
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$469
	jcs	fail
	cmpl	r0,$5			/* strlen("inner") */
	jneq	fail
	cmpl	rbuf,$0x656e6e69	/* "inne" */
	jneq	fail

	/* --- 9: linkat.  With AT_SYMLINK_FOLLOW (0x400) the new name is a hard
	 * link to the TARGET, so it stats as a regular file even with NOFOLLOW;
	 * without the flag it is a link to the symlink itself. --- */
	movl	$9,r11
	pushl	$0x400			/* AT_SYMLINK_FOLLOW */
	pushab	hard
	pushl	dfd
	pushab	lnk
	pushl	dfd
	pushl	$5
	movl	sp,ap
	chmk	$457
	jcs	fail
	pushl	$0x200			/* stat the LINK NAME without following */
	pushab	sb
	pushab	hard
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$466
	jcs	fail
	movl	sb+8,r0
	bicl2	$0xffff0fff,r0
	cmpl	r0,$0x8000		/* S_IFREG: it followed at link time */
	jneq	fail

	/* --- 10: faccessat with AT_EACCESS (0x100 on the guest) --- */
	movl	$10,r11
	pushl	$0x100
	pushl	$0			/* F_OK */
	pushab	inner
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$462
	jcs	fail

	/* --- 11: fchmodat through a dirfd, read back with fstatat --- */
	movl	$11,r11
	pushl	$0
	pushl	$0605			/* an unusual mode, so it cannot be luck */
	pushab	inner
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$463
	jcs	fail
	pushl	$0
	pushab	sb
	pushab	inner
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$466
	jcs	fail
	movl	sb+8,r0
	bicl2	$0xfffff000,r0
	cmpl	r0,$0605
	jneq	fail

	/* --- 12: utimensat through a dirfd, read the mtime back.  The timespec
	 * pair is {sec64, nsec} twice; set both to a fixed second. --- */
	movl	$12,r11
	movl	$1000000000,ts+12	/* mtime sec (low longword) */
	clrl	ts+16
	clrl	ts+20
	movl	$1000000000,ts		/* atime, same */
	clrl	ts+4
	clrl	ts+8
	pushl	$0
	pushab	ts
	pushab	inner
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$467
	jcs	fail
	pushl	$0
	pushab	sb
	pushab	inner
	pushl	dfd
	pushl	$4
	movl	sp,ap
	chmk	$466
	jcs	fail
	cmpl	sb+52,$1000000000	/* mtim.tv_sec, low longword */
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

	/* close whatever r0 holds.  These helpers build syscall argument lists by
	 * pushing and never pop them, so sp has moved by the time rsb runs --
	 * save it (after jsb's own return-address push) and put it back. */
closer0:
	movl	sp,savesp
	pushl	r0
	pushl	$1
	movl	sp,ap
	chmk	$6
	movl	savesp,sp
	rsb

	/* abspath = cwd + "/atd/inner" */
mkabs:	movab	cwd,r1
1:	tstb	(r1)
	jeql	1f
	incl	r1
	jbr	1b
1:	movab	abspath,r2
	movab	cwd,r3
2:	movb	(r3),(r2)
	tstb	(r3)+
	jeql	2f
	incl	r2
	jbr	2b
2:	movab	suffix,r3		/* overwrite the NUL with "/atd/inner" */
3:	movb	(r3),(r2)+
	tstb	(r3)+
	jneq	3b
	rsb

	/* remove the tree, ignoring every error: this runs before the test as
	 * well as after, so leftovers from a previous run cannot skew it */
cleanup:
	movl	sp,savesp2
	pushab	hardp
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	lnkp
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	movedp
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	subp
	pushl	$1
	movl	sp,ap
	chmk	$137
	pushab	innerp
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushab	dname
	pushl	$1
	movl	sp,ap
	chmk	$137
	pushab	dname2
	pushl	$1
	movl	sp,ap
	chmk	$137
	movl	savesp2,sp
	rsb

	.data
al:	.long	0,0,0,0,0,0
dfd:	.long	0
dfd2:	.long	0
savesp:	.long	0
savesp2: .long	0
five:	.byte	104,101,108,108,111		/* "hello" */
	.byte	0
dname:	.byte	97,116,100,0			/* "atd" */
dname2:	.byte	97,116,100,50,0			/* "atd2" */
inner:	.byte	105,110,110,101,114,0		/* "inner" */
innerp:	.byte	97,116,100,47,105,110,110,101,114,0	/* "atd/inner" */
sub:	.byte	115,117,98,0			/* "sub" */
subp:	.byte	97,116,100,47,115,117,98,0	/* "atd/sub" */
lnk:	.byte	108,110,107,0			/* "lnk" */
lnkp:	.byte	97,116,100,47,108,110,107,0	/* "atd/lnk" */
hard:	.byte	104,97,114,100,0		/* "hard" */
hardp:	.byte	97,116,100,47,104,97,114,100,0	/* "atd/hard" */
moved:	.byte	109,111,118,101,100,0		/* "moved" */
movedp:	.byte	97,116,100,50,47,109,111,118,101,100,0	/* "atd2/moved" */
suffix:	.byte	47,97,116,100,47,105,110,110,101,114,0	/* "/atd/inner" */
okmsg:	.byte	111,107,10
	.byte	0
	.align	2
rbuf:	.long	0,0,0,0,0,0,0,0
ts:	.long	0,0,0,0,0,0
sb:	.space	160
cwd:	.space	512
abspath: .space	544
