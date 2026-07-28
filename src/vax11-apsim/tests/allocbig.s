/* Guest-driven allocation cap regression.
 *
 * A hostile guest must not be able to make apsim stage an unbounded syscall
 * buffer.  This drives the SysV semop path with a ~268-million-element sembuf
 * request (nsops = 0x10000000, ~1.6 GiB).  The gbuf_n guard runs *before*
 * semop() and before the guest-read fill loop, so it must reject the count
 * with a prompt EINVAL that the guest can observe.
 *
 * Pre-fix, the count flowed straight into a bare malloc and a 268M-iteration
 * guest-read fill loop before the request ever reached the host:
 *   - if the ~1.6 GiB malloc failed, the old code had no NULL check -> a
 *     NULL-deref SIGSEGV killed apsim;
 *   - if it succeeded, the fill loop spun (multi-second, memory-hungry) and
 *     the host semop then rejected the count with a *different* errno (E2BIG),
 *     so the guest never saw the clean EINVAL this asserts.
 * The exact failure varies by host; what is invariant is that the unfixed
 * emulator does not answer with a prompt EINVAL, so this probe does not print
 * "ok".  With the guard it returns carry+EINVAL immediately.
 *
 * semsys(53) dispatch (SVR2 sem.c): calls[] index -> {semctl=0, semget=1,
 * semop=2}; the guard fires regardless of whether the semid is valid, because
 * it precedes the real semop().  Requires VAX11_UNIVERSE=svr2.
 */
	.text
	.globl	_main
_main:
	.word	0
	/* semop(sid=0, sops=0, nsops=0x10000000) : semsys(2, sid, sops, nsops) */
	pushl	$0x10000000
	pushl	$0
	pushl	$0
	pushl	$2
	pushl	$4
	movl	sp,ap
	chmk	$53
	jcc	fail		/* must FAIL: a clean return or a crash is a regression */
	cmpl	r0,$22		/* EINVAL (shared errno, verbatim to the guest) */
	jneq	fail

	pushl	$3		/* write(1, "ok\n", 3) */
	movab	okmsg,r0
	pushl	r0
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	$1,r0
ex:	pushl	r0
	pushl	$1
	movl	sp,ap
	chmk	$1		/* exit(r0) */
	halt

okmsg:	.byte	111,107,10
	.byte	0
