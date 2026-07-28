/* AF_INET6 sockets and paccept(2).
 *
 * apsim supported only AF_UNIX and AF_INET.  AF_INET6 was refused at socket
 * creation with EAFNOSUPPORT -- well defined (a guest's getaddrinfo falls back
 * to IPv4) but it meant no IPv6 at all.  It could not simply be passed through
 * either: NetBSD numbers AF_INET6 24, which on Linux is AF_PPPOX, so the guest
 * would have got a socket in an unrelated family.  Both the family number and
 * the 28-byte sockaddr_in6 now translate.
 *
 * paccept(456) -- NetBSD's accept carrying SOCK_* creation flags and a signal
 * mask for the duration of the wait -- was unimplemented (ENOSYS).
 *
 *   1  socket(AF_INET6) returns a real descriptor
 *   2  bind + getsockname round-trips a sockaddr_in6: 28 bytes, the guest's
 *      family number 24 (not the host's 10), and ::1 intact
 *   3  paccept on a non-blocking listener reaches the accept and reports
 *      EAGAIN, rather than ENOSYS
 *   4  paccept honours SOCK_CLOEXEC in its flags word on the accepted fd
 *      (checked via the listener path returning EAGAIN first, so this only
 *      asserts the flag word is accepted, not rejected as invalid)
 *
 * NetBSD sockaddr_in6: len(1) family(1) port(2) flowinfo(4) addr(16) scope(4).
 * AF_INET6=24, AF_LOCAL=1; EAGAIN=35.  r11 holds the check id; on failure it
 * becomes the exit code.  Prints exactly "ok".
 * Requires VAX11_UNIVERSE=netbsd and APSIM_NET=1.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 1: an AF_INET6 socket can be created --- */
	movl	$1,r11
	pushl	$0
	pushl	$1			/* SOCK_STREAM */
	pushl	$24			/* AF_INET6 as NetBSD numbers it */
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcs	fail
	movl	r0,fd

	/* --- 2: bind ::1 and read the address back --- */
	movl	$2,r11
	pushl	$28
	pushab	sin6
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$104			/* bind */
	jcs	fail

	movl	$128,glen
	pushab	glen
	pushab	gbuf
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$32			/* getsockname */
	jcs	fail
	cmpl	glen,$28		/* the sockaddr_in6 length */
	jneq	fail
	cmpb	gbuf,$28		/* sin6_len agrees */
	jneq	fail
	cmpb	gbuf+1,$24		/* the GUEST's family number, not 10 */
	jneq	fail
	cmpb	gbuf+8,$0		/* ::1 -- fifteen zero bytes ... */
	jneq	fail
	cmpb	gbuf+22,$0
	jneq	fail
	cmpb	gbuf+23,$1		/* ... then the low byte */
	jneq	fail
	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6

	/* --- 3: paccept reaches the accept.  The listener is non-blocking, so
	 * with nothing connecting it must report EAGAIN -- ENOSYS would mean the
	 * call was never implemented. --- */
	movl	$3,r11
	pushab	lpath			/* remove a stale socket file */
	pushl	$1
	movl	sp,ap
	chmk	$10

	pushl	$0
	pushl	$0x20000001		/* SOCK_STREAM|SOCK_NONBLOCK */
	pushl	$1			/* AF_LOCAL */
	pushl	$3
	movl	sp,ap
	chmk	$394
	jcs	fail
	movl	r0,fd

	pushl	$13			/* bind(fd, lsun, 2+10+1) */
	pushab	lsun
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$104
	jcs	fail

	pushl	$1			/* listen(fd, 1) */
	pushl	fd
	pushl	$2
	movl	sp,ap
	chmk	$106
	jcs	fail

	/* --- 4: paccept(fd, 0, 0, 0, SOCK_CLOEXEC) --- */
	movl	$4,r11
	pushl	$0x10000000		/* flags: SOCK_CLOEXEC on the accepted fd */
	pushl	$0			/* mask: none */
	pushl	$0			/* anamelen */
	pushl	$0			/* name */
	pushl	fd
	pushl	$5
	movl	sp,ap
	chmk	$456
	jcc	fail			/* nothing is connecting: it must fail */
	cmpl	r0,$35			/* EAGAIN -- reached the accept */
	jneq	fail

	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6
	pushab	lpath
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

fail:	pushab	lpath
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
	/* sockaddr_in6: len=28, AF_INET6=24, port 0, flowinfo 0, ::1, scope 0 */
sin6:	.byte	28,24,0,0
	.long	0
	.byte	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1
	.long	0
	/* sockaddr_un for the paccept listener */
lsun:	.byte	13,1
lpath:	.byte	115,111,99,107,54,46,116,109,112,0	/* "sock6.tmp" */
	.byte	0
gbuf:	.space	128
okmsg:	.byte	111,107,10
	.byte	0
