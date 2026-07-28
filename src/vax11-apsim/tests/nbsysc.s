/* NetBSD low-number syscall collisions, round 2.
 *
 * NetBSD parks several syscalls on numbers the a.out/BSD and SysV lineages use
 * for something entirely different.  apsim's shared switch answered with the
 * BSD/SysV handler, so the guest silently got the wrong call:
 *
 *   49 __getlogin   ran SVR2 msgsys  -> EINVAL; logname(1) printed nothing
 *   46 sigaction13  ran BSD setgid   -- a signal call performing a credential op
 *   7/18/48/52/53/63 likewise ran wait/stat/ssig/shmsys/semsys/ulimit
 *
 * and several real NetBSD calls had no handler at all.  This probe checks:
 *
 *   1-3  __setlogin(50) + __getlogin(49) round-trip (the confirmed logname bug)
 *   4    a colliding compat_* number (46) reports ENOSYS instead of running
 *        setgid -- the check that the BSD handler is no longer reached
 *   5    __syscall(198) indirection: the quad-word code reaches the same
 *        handler as the direct number (getpid)
 *   6    getrandom(91) fills the requested byte count
 *   7-8  ftruncate(201) and truncate(200) with 64-bit lengths, each verified
 *        by lseek(199) SEEK_END
 *
 * r11 holds the running test id; on failure it becomes the exit code.  Prints
 * exactly "ok".  Requires VAX11_UNIVERSE=netbsd; the ENOSYS check logs a
 * diagnostic, so run with stderr discarded.
 */
	.text
	.globl	_main
_main:
	.word	0

	/* --- 1: __setlogin(50) accepts a name --- */
	movl	$1,r11
	pushab	lname
	pushl	$1
	movl	sp,ap
	chmk	$50
	jcs	fail

	/* --- 2: __getlogin(49) returns it (NOT msgsys) --- */
	movl	$2,r11
	pushl	$16
	pushab	lbuf
	pushl	$2
	movl	sp,ap
	chmk	$49
	jcs	fail

	/* --- 3: the bytes are "apsimtst" + NUL padding --- */
	movl	$3,r11
	cmpl	lbuf,$0x69737061	/* 'a','p','s','i' */
	jneq	fail
	cmpl	lbuf+4,$0x7473746d	/* 'm','t','s','t' */
	jneq	fail
	cmpb	lbuf+8,$0		/* NUL-padded, as copyout of s_login */
	jneq	fail

	/* --- 4: colliding compat number 46 -> ENOSYS(78), not setgid --- */
	movl	$4,r11
	pushl	$0
	movl	sp,ap
	chmk	$46
	jcc	fail			/* carry clear = it "worked" -> wrong handler ran */
	cmpl	r0,$78
	jneq	fail

	/* --- 5: __syscall(198) with a quad code reaches getpid like number 20 --- */
	movl	$5,r11
	pushl	$0			/* code high longword */
	pushl	$20			/* code low  = SYS_getpid */
	pushl	$2
	movl	sp,ap
	chmk	$198
	jcs	fail
	movl	r0,pid1
	pushl	$0			/* direct getpid */
	movl	sp,ap
	chmk	$20
	jcs	fail
	cmpl	r0,pid1
	jneq	fail

	/* --- 6: getrandom(91) fills the requested count --- */
	movl	$6,r11
	pushl	$0			/* flags */
	pushl	$16			/* buflen */
	pushab	rbuf
	pushl	$3
	movl	sp,ap
	chmk	$91
	jcs	fail
	cmpl	r0,$16
	jneq	fail

	/* --- open a scratch file and write 10 bytes --- */
	movl	$7,r11
	pushl	$384			/* mode 0600 */
	pushl	$1538			/* O_RDWR|O_CREAT|O_TRUNC (0x602) */
	pushab	fname
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd

	pushl	$10
	pushab	wbuf
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$4
	jcs	fail

	/* --- 7: ftruncate(201) to 4 (64-bit length), checked by lseek(199) END --- */
	pushl	$0			/* length high */
	pushl	$4			/* length low  */
	pushl	$0			/* PAD */
	pushl	fd
	pushl	$4
	movl	sp,ap
	chmk	$201
	jcs	fail

	pushl	$2			/* SEEK_END */
	pushl	$0			/* offset high */
	pushl	$0			/* offset low  */
	pushl	$0			/* PAD */
	pushl	fd
	pushl	$5
	movl	sp,ap
	chmk	$199
	jcs	fail
	cmpl	r0,$4
	jneq	fail

	/* --- 8: truncate(200) the path to 2, checked the same way --- */
	movl	$8,r11
	pushl	$0			/* length high */
	pushl	$2			/* length low  */
	pushl	$0			/* PAD */
	pushab	fname
	pushl	$4
	movl	sp,ap
	chmk	$200
	jcs	fail

	pushl	$2			/* SEEK_END */
	pushl	$0
	pushl	$0
	pushl	$0
	pushl	fd
	pushl	$5
	movl	sp,ap
	chmk	$199
	jcs	fail
	cmpl	r0,$2
	jneq	fail

	/* clean up: close + unlink */
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6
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

fail:	pushab	fname			/* best-effort cleanup, then exit r11 */
	pushl	$1
	movl	sp,ap
	chmk	$10
	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	.data
lname:	.byte	97,112,115,105,109,116,115,116	/* "apsimtst" */
	.byte	0
lbuf:	.long	0,0,0,0
rbuf:	.long	0,0,0,0
pid1:	.long	0
fd:	.long	0
wbuf:	.byte	65,66,67,68,69,70,71,72,73,74	/* 10 bytes */
	.byte	0
fname:	.byte	110,98,115,121,115,99,46,116,109,112	/* "nbsysc.tmp" */
	.byte	0
okmsg:	.byte	111,107,10
	.byte	0
