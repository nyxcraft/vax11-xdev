/* Returning a socket address to the guest: AF_UNIX paths and the in/out addrlen.
 *
 * sockaddr_h2g used to write a fixed 16 bytes and always report 16.  For
 * AF_INET that happens to be exactly right, which is why it went unnoticed --
 * but it threw an AF_UNIX address away completely: getsockname/getpeername/
 * accept on a bound Unix socket handed back a well-formed sockaddr_un whose
 * sun_path was all zeroes, so a program could not learn the name it had just
 * bound.  It also ignored the caller's buffer size entirely.
 *
 *   1  bind + getsockname on AF_UNIX returns the exact path that was bound
 *   2  ...and reports addrlen = 2 + strlen(path) + 1, not 16
 *   3  a SHORT buffer is truncated to what fits, but the caller is still told
 *      the full length (POSIX in/out semantics -- how it learns to retry bigger)
 *   4  an unnamed socket (one end of a socketpair) reports just the 2-byte
 *      header, not a bogus 16
 *   5  AF_INET is unchanged: 16 bytes, family and address verbatim
 *
 * NetBSD sockaddr_un is {uint8 sun_len; uint8 sun_family; char sun_path[104]};
 * sockaddr_in is {uint8 sin_len; uint8 sin_family; uint16 port; uint32 addr}.
 * AF_LOCAL=1, AF_INET=2.  The socket is bound at "sockad.tmp" in the CWD (the
 * suite's *.tmp are gitignored); it is unlinked on every exit path.  r11 holds
 * the check id; on failure it becomes the exit code.  Prints exactly "ok".
 * Requires VAX11_UNIVERSE=netbsd and APSIM_NET=1.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	pushab	spath			/* remove any stale socket file */
	pushl	$1
	movl	sp,ap
	chmk	$10

	/* --- 1: bind an AF_LOCAL socket and read its name back --- */
	movl	$1,r11
	pushl	$0
	pushl	$1			/* SOCK_STREAM */
	pushl	$1			/* AF_LOCAL */
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcs	fail
	movl	r0,fd

	pushl	$13			/* bind(fd, sun, 2 + 10 + 1) */
	pushab	sun
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$104
	jcs	fail

	movl	$128,glen
	pushab	glen
	pushab	gbuf
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$32			/* getsockname */
	jcs	fail
	cmpb	gbuf+1,$1		/* sun_family = AF_LOCAL */
	jneq	fail
	cmpl	gbuf+2,$0x6b636f73	/* "sock" */
	jneq	fail
	cmpl	gbuf+6,$0x742e6461	/* "ad.t" */
	jneq	fail

	/* --- 2: addrlen is 2 + 10 + 1 = 13, and sun_len agrees --- */
	movl	$2,r11
	cmpl	glen,$13
	jneq	fail
	cmpb	gbuf,$13
	jneq	fail

	/* --- 3: a short buffer truncates the copy but reports the full length --- */
	movl	$3,r11
	movb	$0xee,gbuf2+6		/* sentinel just past the 6 bytes we allow */
	movl	$6,glen
	pushab	glen
	pushab	gbuf2
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$32
	jcs	fail
	cmpl	glen,$13		/* full length reported... */
	jneq	fail
	cmpb	gbuf2+1,$1		/* ...and 6 bytes really landed */
	jneq	fail
	cmpb	gbuf2+2,$115		/* 's' */
	jneq	fail
	cmpb	gbuf2+6,$0xee		/* nothing written past the buffer */
	jneq	fail

	pushl	fd			/* done with the bound socket */
	pushl	$1
	movl	sp,ap
	chmk	$6
	pushab	spath
	pushl	$1
	movl	sp,ap
	chmk	$10

	/* --- 4: an unnamed socket reports the 2-byte header only --- */
	movl	$4,r11
	pushab	sv
	pushl	$0
	pushl	$1
	pushl	$1
	pushl	$4
	movl	sp,ap
	chmk	$135			/* socketpair */
	jcs	fail
	movl	$128,glen
	pushab	glen
	pushab	gbuf
	pushl	sv
	pushl	$3
	movl	sp,ap
	chmk	$32
	jcs	fail
	cmpl	glen,$2
	jneq	fail
	pushl	sv
	pushl	$1
	movl	sp,ap
	chmk	$6
	pushl	sv+4
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 5: AF_INET is still exactly 16 bytes, address verbatim --- */
	movl	$5,r11
	pushl	$0
	pushl	$1
	pushl	$2			/* AF_INET */
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcs	fail
	movl	r0,fd
	pushl	$16			/* bind(fd, sin, 16) -- 127.0.0.1 port 0 */
	pushab	sin
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$104
	jcs	fail
	movl	$128,glen
	pushab	glen
	pushab	gbuf
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$32
	jcs	fail
	cmpl	glen,$16
	jneq	fail
	cmpb	gbuf+1,$2		/* AF_INET */
	jneq	fail
	cmpb	gbuf+4,$127		/* 127.0.0.1, network order */
	jneq	fail
	cmpb	gbuf+7,$1
	jneq	fail
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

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

fail:	pushab	spath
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
fd:	.long	0
glen:	.long	0
sv:	.long	0,0
	/* sockaddr_un: len=13, family=AF_LOCAL, "sockad.tmp" + NUL */
sun:	.byte	13,1
spath:	.byte	115,111,99,107,97,100,46,116,109,112,0
	/* sockaddr_in: len=16, AF_INET, port 0, 127.0.0.1 */
sin:	.byte	16,2,0,0,127,0,0,1,0,0,0,0,0,0,0,0
gbuf:	.space	128
gbuf2:	.space	128
okmsg:	.byte	111,107,10
	.byte	0
