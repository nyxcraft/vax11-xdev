/* BSD Net/2 personality probe (VAX11_UNIVERSE=net2).
 *
 * Net/2 sits between 4.3 and 4.4 and is not either one.  It already has 4.4's
 * LOW numbering -- sockets at 27-32, sigaction 46, sigprocmask 48, sigpending
 * 52, getppid 39, geteuid 25, getegid 43 -- but it predates the migration that
 * moved stat/lseek/truncate/getrlimit/mmap up into 188-204 to carry a quad
 * off_t and a 96-byte struct stat.  Those stay at their 4.3 numbers with their
 * 4.3 shapes:
 *
 *	lseek 19 (long offset)   stat 38   lstat 40   fstat 62
 *	mmap 71 (6 args)         truncate 129   ftruncate 130
 *	getrlimit 144   setrlimit 145   getdirentries 156
 *
 * So running Net/2 under the 4.4 personality is wrong in one direction and
 * under 4.3 in the other, and this test pins both ends:
 *
 *   fstat(62) must fill 4.2's 64-BYTE struct stat -- st_size at 20, not at 48.
 *     Net/2's own <sys/stat.h> is 4.2's layout with st_flags and st_gen where
 *     the spares were, and dev_t is still a short, so the size does not change.
 *   getdirentries(156) must return 4.2 records: d_namlen is the u_short at
 *     offset 6, NOT 4.4's d_type/d_namlen byte pair.
 *   sigaction(46) and sigpending(52) must work, which is what 4.3 cannot do.
 *   getppid(39) must not be 4.1's setpgrp no-op.
 */
	.text
	.globl	_main
_main:
	.word	0

	/* ---- open("/") and fstat it on the OLD number ---------------- */
	pushl	$0
	pushl	$slash
	pushl	$2
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd

	pushl	$statbuf
	pushl	fd
	pushl	$2
	movl	sp,ap
	chmk	$62			/* fstat, 4.3's number */
	jcs	fail

	movzwl	statbuf+8,r0		/* st_mode */
	bicl2	$~0170000,r0
	cmpl	r0,$0040000
	jneq	fail

	/* 4.2 layout: st_size is the long at 20.  In 4.4's it is the quad at
	 * 48 and offset 20 holds st_rdev, which for a directory is 0 -- so
	 * this is exactly the discriminator between the two writers.
	 */
	tstl	statbuf+20
	jeql	fail

	/* ---- getdirentries(156) with 4.2 records --------------------- */
	pushl	$basep
	pushl	$512
	pushl	$dbuf
	pushl	fd
	pushl	$4
	movl	sp,ap
	chmk	$156
	jcs	fail
	tstl	r0
	jeql	fail

	movzwl	dbuf+4,r1		/* d_reclen */
	cmpl	r1,$8
	jlss	fail
	movzwl	dbuf+6,r2		/* d_namlen as a u_short -- the 4.2 form */
	tstl	r2
	jeql	fail
	cmpl	r2,$255
	jgtr	fail
	movab	dbuf+8,r3
	movb	(r3)[r2],r4
	tstb	r4
	jneq	fail			/* name[namlen] is the NUL */
	addl3	$9,r2,r0
	cmpl	r1,r0
	jlss	fail

	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* ---- lseek on the OLD number, with a plain long offset ------- */
	pushl	$0600
	pushl	$0x601
	pushl	$tmpf
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd

	pushl	$0			/* SEEK_SET */
	pushl	$1234
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$19			/* lseek, 4.3's number and shape */
	jcs	fail
	cmpl	r0,$1234
	jneq	fail

	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6
	pushl	$tmpf
	pushl	$1
	movl	sp,ap
	chmk	$10

	/* ---- getppid(39), which 4.1 spends on setpgrp --------------- */
	pushl	$0
	movl	sp,ap
	chmk	$39
	jcs	fail
	tstl	r0
	jeql	fail

	/* ---- sigaction(46) + sigpending(52) ------------------------- */
	movl	$handler,act+0
	clrl	act+4
	clrl	act+8
	pushl	$0
	pushl	$act
	pushl	$30
	pushl	$3
	movl	sp,ap
	chmk	$46
	jcs	fail

	pushl	$0x20000000
	pushl	$1			/* SIG_BLOCK */
	pushl	$2
	movl	sp,ap
	chmk	$48
	jcs	fail

	chmk	$20
	pushl	$30
	pushl	r0
	pushl	$2
	movl	sp,ap
	chmk	$37
	jcs	fail
	tstl	caught
	jneq	fail

	pushl	$0
	movl	sp,ap
	chmk	$52			/* sigpending */
	jcs	fail
	bitl	$0x20000000,r0
	jeql	fail

	pushl	$0
	pushl	$3			/* SIG_SETMASK, empty */
	pushl	$2
	movl	sp,ap
	chmk	$48
	jcs	fail
	tstl	caught
	jeql	fail

	pushl	$3
	pushl	$okmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1

fail:
	pushl	$5
	pushl	$badmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$1
	pushl	$1
	movl	sp,ap
	chmk	$1

handler:
	.word	0
	movl	$1,caught
	ret

	.data
slash:	.asciz	"/"
tmpf:	.asciz	"apsim-net2.tmp"
okmsg:	.asciz	"ok\n"
badmsg:	.asciz	"bad\n"
	.align	2
fd:	.long	0
basep:	.long	0
caught:	.long	0
act:	.long	0,0,0
statbuf:
	.space	96
dbuf:	.space	512
