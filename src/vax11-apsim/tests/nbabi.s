/* NetBSD syscall-ABI regression:
 *
 *  - getppid is NetBSD syscall 39 (the number the BSD lineage used for old
 *    setpgrp).  Self-checking without a fixed pid: the parent stores its getpid
 *    in ppexp, forks, and the child's getppid(39) must equal ppexp.  The old
 *    setpgrp-no-op returned 0 and failed the compare.
 *
 *  - An unimplemented syscall number must return ENOSYS(78), not EINVAL(22), so
 *    a program can feature-detect and fall back.  Syscall 511 is unassigned.
 *
 * The child prints "ok" only if both hold.  Run with VAX11_UNIVERSE=netbsd; the
 * ENOSYS check writes a diagnostic to stderr, so invoke with stderr discarded.
 */
	.text
	.globl	_main
_main:
	.word	0

	pushl	$0			/* getpid() -> r0 */
	movl	sp,ap
	chmk	$20
	movl	r0,ppexp

	pushl	$0			/* fork(): r1 = 0 parent / 1 child */
	movl	sp,ap
	chmk	$2
	tstl	r1
	jneq	child			/* r1==1 -> child */

	/* parent: wait4(-1,&st,0,0); exit 0 */
	pushl	$0
	pushl	$0
	pushab	st
	pushl	$-1
	pushl	$4
	movl	sp,ap
	chmk	$449
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

child:	/* getppid(39) must equal the parent's pid we stored */
	pushl	$0
	movl	sp,ap
	chmk	$39
	cmpl	r0,ppexp
	jneq	bad

	/* unimplemented syscall 511 -> must fail with ENOSYS(78) */
	pushl	$0
	movl	sp,ap
	chmk	$511
	jcc	bad			/* carry clear = it "succeeded" -> bug */
	cmpl	r0,$78
	jneq	bad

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

bad:	pushl	$1
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

ppexp:	.long	0
st:	.long	0
okmsg:	.byte	111, 107, 10
	.byte	0
