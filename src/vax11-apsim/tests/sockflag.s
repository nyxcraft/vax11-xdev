/* NetBSD socket type-flag and domain translation.
 *
 * NetBSD packs creation flags into the HIGH bits of socket()'s `type`
 * (SOCK_CLOEXEC 0x10000000, SOCK_NONBLOCK 0x20000000, mask 0xf0000000) where
 * Linux uses entirely different values.  apsim passed the word through raw, and
 * Linux REJECTS unrecognised type bits -- so a guest asking for
 * SOCK_STREAM|SOCK_CLOEXEC did not merely lose the flag, it got EINVAL and no
 * socket at all.  The domain went through raw too: NetBSD's AF_INET6 (24) is
 * Linux's AF_PPPOX, so a guest probing for IPv6 could get a socket in an
 * unrelated family instead of a clean refusal.
 *
 *   1  socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC) succeeds
 *   2  ...and the descriptor really has FD_CLOEXEC set
 *   3  socket(AF_INET, SOCK_STREAM|SOCK_NONBLOCK) succeeds with O_NONBLOCK set
 *   4  plain socket(AF_INET, SOCK_STREAM) leaves both clear
 *   5  socketpair(AF_LOCAL, SOCK_STREAM|SOCK_CLOEXEC) sets it on BOTH ends
 *   6  a family apsim cannot express is refused with EAFNOSUPPORT(47) rather
 *      than silently created in another family (AF_INET6 is supported now;
 *      sock6.s covers it)
 *
 * NetBSD errno: EAFNOSUPPORT 47.  F_GETFD=1, F_GETFL=3; FD_CLOEXEC=1,
 * O_NONBLOCK=4.
 *
 * r11 holds the running test id; on failure it becomes the exit code.  Prints
 * exactly "ok".  Requires VAX11_UNIVERSE=netbsd and APSIM_NET=1.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 1: socket with SOCK_CLOEXEC succeeds --- */
	movl	$1,r11
	pushl	$0			/* protocol */
	pushl	$0x10000001		/* SOCK_STREAM|SOCK_CLOEXEC */
	pushl	$2			/* AF_INET */
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcs	fail
	movl	r0,fd

	/* --- 2: ...and FD_CLOEXEC is actually set --- */
	movl	$2,r11
	pushl	$0			/* fcntl(fd, F_GETFD, 0) */
	pushl	$1
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$92
	jcs	fail
	bicl2	$0xfffffffe,r0
	tstl	r0
	jeql	fail			/* must be SET */
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 3: SOCK_NONBLOCK sets O_NONBLOCK on the descriptor --- */
	movl	$3,r11
	pushl	$0
	pushl	$0x20000001		/* SOCK_STREAM|SOCK_NONBLOCK */
	pushl	$2
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcs	fail
	movl	r0,fd
	pushl	$0			/* fcntl(fd, F_GETFL, 0) */
	pushl	$3
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$92
	jcs	fail
	bicl2	$0xfffffffb,r0		/* O_NONBLOCK = 4 */
	tstl	r0
	jeql	fail			/* must be SET */
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 4: a plain socket has neither flag --- */
	movl	$4,r11
	pushl	$0
	pushl	$1			/* SOCK_STREAM */
	pushl	$2
	pushl	$3
	movl	sp,ap
	chmk	$394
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
	jneq	fail			/* FD_CLOEXEC must be CLEAR */
	pushl	$0
	pushl	$3
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$92
	jcs	fail
	bicl2	$0xfffffffb,r0
	tstl	r0
	jneq	fail			/* O_NONBLOCK must be CLEAR */
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 5: socketpair honours the flag on BOTH descriptors --- */
	movl	$5,r11
	pushab	sv
	pushl	$0
	pushl	$0x10000001		/* SOCK_STREAM|SOCK_CLOEXEC */
	pushl	$1			/* AF_LOCAL */
	pushl	$4
	movl	sp,ap
	chmk	$135
	jcs	fail

	pushl	$0			/* sv[0] */
	pushl	$1
	pushl	sv
	pushl	$3
	movl	sp,ap
	chmk	$92
	jcs	fail
	bicl2	$0xfffffffe,r0
	tstl	r0
	jeql	fail
	pushl	$0			/* sv[1] */
	pushl	$1
	pushl	sv+4
	pushl	$3
	movl	sp,ap
	chmk	$92
	jcs	fail
	bicl2	$0xfffffffe,r0
	tstl	r0
	jeql	fail
	pushl	sv
	pushl	$1
	movl	sp,ap
	chmk	$6
	pushl	sv+4
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 6: a family apsim's sockaddr layer cannot express is refused
	 * cleanly rather than passed through to mean something else on the host.
	 * (AF_INET6 used to be tested here; it is supported now -- see sock6.s --
	 * so this uses AF_APPLETALK, which NetBSD numbers 16.) --- */
	movl	$6,r11
	pushl	$0
	pushl	$1			/* SOCK_STREAM */
	pushl	$16			/* AF_APPLETALK: no sockaddr support */
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcc	fail			/* must FAIL */
	cmpl	r0,$47			/* EAFNOSUPPORT */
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

fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0
fd:	.long	0
sv:	.long	0,0
okmsg:	.byte	111,107,10
	.byte	0
