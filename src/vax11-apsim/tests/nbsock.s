/* NetBSD low-cluster socket-ABI regression.
 *
 * NetBSD assigns syscalls 27-32 to recvmsg/sendmsg/recvfrom/accept/getpeername/
 * getsockname -- numbers the BSD lineage uses for alarm/fstat/pause/utime/stty/
 * gtty.  apsim routes them (under the NetBSD personality) to its socket handlers
 * and translates the msghdr ancillary data between NetBSD's cmsg layout and the
 * host's.  This exercises them over an AF_LOCAL socketpair:
 *
 *   sendmsg(28)/recvmsg(27): a data byte plus an SCM_RIGHTS fd (a pipe read end
 *     holding 'Z'); the received fd must read back 'Z' -- proving the guest cmsg
 *     buffer is parsed on send and rebuilt on receive.
 *   getsockname(32)/getpeername(31): must succeed (not stty/gtty).
 *   recvfrom(29): a byte written and read back (not pause()).
 *   accept(30): a queued AF_LOCAL connection is accepted and a byte pushed
 *     through the accepted descriptor.  This one is the easiest of the six
 *     to get wrong quietly: BSD 30 is utime, which takes a path and a time
 *     buffer and can plausibly RETURN 0, so a broken remap looks like a
 *     successful accept that yields fd 0.  Pushing data through it is what
 *     tells the two apart.
 *
 * Requires VAX11_UNIVERSE=netbsd and APSIM_NET=1.  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0

	pushl	$0			/* pipe2(pipefd, 0) */
	pushab	pipefd
	pushl	$2
	movl	sp,ap
	chmk	$453
	jcs	fail

	pushl	$1			/* write(pipefd[1], "Z", 1) */
	pushab	zbuf
	pushl	pipefd+4
	pushl	$3
	movl	sp,ap
	chmk	$4
	jcs	fail

	pushab	sv			/* socketpair(AF_LOCAL=1, SOCK_STREAM=1, 0, sv) */
	pushl	$0
	pushl	$1
	pushl	$1
	pushl	$4
	movl	sp,ap
	chmk	$135
	jcs	fail

	/* SCM_RIGHTS cmsg: {cmsg_len=16, level=SOL_SOCKET(0xffff), type=1, fd} */
	movl	$16,scmsg
	movl	$0xffff,scmsg+4
	movl	$1,scmsg+8
	movl	pipefd,scmsg+12

	/* send msghdr: iov={databuf,1}, control=&scmsg, controllen=16 */
	movab	databuf,siov
	movl	$1,siov+4
	movab	siov,smsg+8
	movl	$1,smsg+12
	movab	scmsg,smsg+16
	movl	$16,smsg+20

	pushl	$0			/* sendmsg(sv[0], &smsg, 0) [NetBSD 28] */
	pushab	smsg
	pushl	sv
	pushl	$3
	movl	sp,ap
	chmk	$28
	jcs	fail

	/* recv msghdr: iov={rbuf,4}, control=&rcmsg, controllen=16 */
	movab	rbuf,riov
	movl	$4,riov+4
	movab	riov,rmsg+8
	movl	$1,rmsg+12
	movab	rcmsg,rmsg+16
	movl	$16,rmsg+20

	pushl	$0			/* recvmsg(sv[1], &rmsg, 0) [NetBSD 27] */
	pushab	rmsg
	pushl	sv+4
	pushl	$3
	movl	sp,ap
	chmk	$27
	jcs	fail
	cmpl	r0,$1
	jneq	fail
	cmpb	rbuf,$65		/* data 'A' arrived */
	jneq	fail

	pushl	$1			/* read(received fd, finalbuf, 1) -> 'Z' */
	pushab	finalbuf
	pushl	rcmsg+12
	pushl	$3
	movl	sp,ap
	chmk	$3
	jcs	fail
	cmpb	finalbuf,$90		/* 'Z' from the passed pipe fd */
	jneq	fail

	/* getsockname(sv[0], sabuf, &salen) [NetBSD 32] must succeed (not gtty) */
	movl	$128,salen
	pushab	salen
	pushab	sabuf
	pushl	sv
	pushl	$3
	movl	sp,ap
	chmk	$32
	jcs	fail

	/* getpeername(sv[0], sabuf, &salen) [NetBSD 31] must succeed (not stty) */
	movl	$128,salen
	pushab	salen
	pushab	sabuf
	pushl	sv
	pushl	$3
	movl	sp,ap
	chmk	$31
	jcs	fail

	/* recvfrom(29) round-trip: write a byte on sv[0], recvfrom on sv[1] */
	pushl	$1			/* write(sv[0], databuf, 1) */
	pushab	databuf
	pushl	sv
	pushl	$3
	movl	sp,ap
	chmk	$4
	jcs	fail
	pushl	$0			/* recvfrom(sv[1], rbuf, 4, 0, 0, 0) [NetBSD 29] */
	pushl	$0
	pushl	$0
	pushl	$4
	pushab	rbuf
	pushl	sv+4
	pushl	$6
	movl	sp,ap
	chmk	$29
	jcs	fail
	cmpb	rbuf,$65
	jneq	fail

	/* accept(30) over a listener that already has a connection queued, so it
	 * returns without a second process. */
	pushab	apath			/* remove a stale socket file */
	pushl	$1
	movl	sp,ap
	chmk	$10

	pushl	$0			/* socket(AF_LOCAL, SOCK_STREAM, 0) */
	pushl	$1
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcs	fail
	movl	r0,lfd

	pushl	$13			/* bind(lfd, asun, 13) */
	pushab	asun
	pushl	lfd
	pushl	$3
	movl	sp,ap
	chmk	$104
	jcs	fail

	pushl	$1			/* listen(lfd, 1) */
	pushl	lfd
	pushl	$2
	movl	sp,ap
	chmk	$106
	jcs	fail

	pushl	$0			/* the client socket */
	pushl	$1
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcs	fail
	movl	r0,cfd

	pushl	$13			/* connect(cfd, asun, 13) */
	pushab	asun
	pushl	cfd
	pushl	$3
	movl	sp,ap
	chmk	$98
	jcs	fail

	pushl	$0			/* accept(lfd, 0, 0) [NetBSD 30] */
	pushl	$0
	pushl	lfd
	pushl	$3
	movl	sp,ap
	chmk	$30
	jcs	fail
	movl	r0,afd

	pushl	$1			/* write(afd, databuf, 1) -- 'A' */
	pushab	databuf
	pushl	afd
	pushl	$3
	movl	sp,ap
	chmk	$4
	jcs	fail
	clrl	abuf
	pushl	$1			/* read(cfd, abuf, 1) */
	pushab	abuf
	pushl	cfd
	pushl	$3
	movl	sp,ap
	chmk	$3
	jcs	fail
	cmpb	abuf,$65		/* it really is a connected socket */
	jneq	fail
	pushab	apath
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

fail:	pushl	$1
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

databuf: .byte	65, 0, 0, 0
zbuf:	.byte	90, 0, 0, 0
siov:	.long	0, 0
smsg:	.long	0, 0, 0, 0, 0, 0, 0
scmsg:	.long	0, 0, 0, 0
rbuf:	.long	0
riov:	.long	0, 0
rmsg:	.long	0, 0, 0, 0, 0, 0, 0
rcmsg:	.long	0, 0, 0, 0
finalbuf: .long	0
pipefd:	.long	0, 0
sv:	.long	0, 0
salen:	.long	0
sabuf:	.long	0, 0, 0, 0, 0, 0, 0, 0
	.long	0, 0, 0, 0, 0, 0, 0, 0
	.long	0, 0, 0, 0, 0, 0, 0, 0
	.long	0, 0, 0, 0, 0, 0, 0, 0
lfd:	.long	0
cfd:	.long	0
afd:	.long	0
abuf:	.long	0
asun:	.byte	13, 1
apath:	.byte	110, 98, 97, 99, 99, 46, 116, 109, 112, 0	/* "nbacc.tmp" */
	.byte	0
	.align	2
okmsg:	.byte	111, 107, 10
	.byte	0
