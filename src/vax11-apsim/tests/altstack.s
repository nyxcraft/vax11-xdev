/* sigaltstack(2): the query form, and what a handler sees while it is running.
 *
 * apsim tracked an alternate stack well enough to RUN a handler on it -- that
 * part was already right, including the rule that a nested handler does not
 * switch again -- but the syscall around it was wrong in ways only a program
 * that asks questions notices:
 *
 *  - the query reported the DERIVED TOP as ss_sp and a fabricated 0x4000 as
 *    ss_size, so the ordinary save-and-restore idiom
 *        sigaltstack(&new, &old); ...; sigaltstack(&old, 0);
 *    did not restore anything.  It set the stack to (base+size)+0x4000 and
 *    drifted further every time round, which is the sort of thing that works
 *    in testing and falls over in a long-running program.
 *  - ss_flags never reported SS_ONSTACK, so a handler could not find out it
 *    was running on the alternate stack -- the one question the query form
 *    exists to answer, and what a library uses to decide whether it may
 *    install its own.
 *  - the stack could be changed while a handler was standing on it, and a
 *    bad size or a junk flag word was accepted silently.
 *
 *   1  set an alternate stack, then query: ss_sp and ss_size come back exactly
 *      as given, not derived
 *   2  the save/restore idiom is idempotent -- restoring the saved value twice
 *      more leaves it unchanged
 *   3  with no alternate stack, the query reports SS_DISABLE
 *   4  a size below MINSIGSTKSZ (8192) is refused with ENOMEM
 *   5  an unknown flag bit is refused with EINVAL
 *   6  a handler running on the alternate stack sees SS_ONSTACK in the query
 *   7  ...and its stack pointer really is inside the alternate stack
 *   8  ...and it cannot change the stack out from under itself: EPERM
 *   9  after the handler returns, SS_ONSTACK is clear again
 *  10  SS_DISABLE turns it off, and the query then reports SS_DISABLE
 *
 * stack_t is {ss_sp, ss_size, ss_flags} at +0/+4/+8 (sys/sigtypes.h).
 * SS_ONSTACK 1, SS_DISABLE 4; MINSIGSTKSZ 8192.  NetBSD ENOMEM 12, EINVAL 22,
 * EPERM 1.  __sigaltstack14=281, __sigaction_sigtramp=340, kill=37, getpid=20.
 * SA_ONSTACK is sa_flags bit 0 in apsim's encoding (Gsig_onstack).
 *
 * r11 holds the check id; on failure it becomes the exit code.  Prints exactly
 * "ok".  Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 3: nothing set yet, so the query reports SS_DISABLE --- */
	movl	$3,r11
	pushab	oss
	pushl	$0
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	bitl	$4,oss+8		/* SS_DISABLE */
	jeql	fail

	/* --- 4: a stack smaller than MINSIGSTKSZ is refused --- */
	movl	$4,r11
	movab	stk,ss
	movl	$4096,ss+4		/* below 8192 */
	movl	$0,ss+8
	pushl	$0
	pushab	ss
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcc	fail			/* must FAIL */
	cmpl	r0,$12			/* ENOMEM */
	jneq	fail

	/* --- 5: an unknown flag bit is refused --- */
	movl	$5,r11
	movab	stk,ss
	movl	$16384,ss+4
	movl	$2,ss+8			/* neither SS_ONSTACK nor SS_DISABLE */
	pushl	$0
	pushab	ss
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcc	fail
	cmpl	r0,$22			/* EINVAL */
	jneq	fail

	/* --- 1: set it, then query: exactly what was given comes back --- */
	movl	$1,r11
	movab	stk,ss
	movl	$16384,ss+4
	movl	$0,ss+8
	pushab	oss
	pushab	ss
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	pushab	oss			/* now query it */
	pushl	$0
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	movab	stk,r0
	cmpl	oss,r0			/* ss_sp is the BASE we gave */
	jneq	fail
	cmpl	oss+4,$16384		/* ss_size is the SIZE we gave */
	jneq	fail
	bitl	$4,oss+8
	jneq	fail			/* not disabled */

	/* --- 2: save/restore is idempotent.  Feed the queried value straight
	 * back twice; the third query must still match the first. --- */
	movl	$2,r11
	pushl	$0
	pushab	oss
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	pushl	$0
	pushab	oss
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	pushab	oss2
	pushl	$0
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	movab	stk,r0
	cmpl	oss2,r0			/* still the original base */
	jneq	fail
	cmpl	oss2+4,$16384		/* still the original size */
	jneq	fail

	/* --- 6/7/8: install an SA_ONSTACK handler and raise the signal --- */
	movab	hdlr,sa
	movl	$0,sa+4
	movl	$0,sa+8
	movl	$0,sa+12
	movl	$0,sa+16
	movl	$1,sa+20		/* sa_flags = SA_ONSTACK */
	pushl	$0			/* vers != 3 -> synthetic delivery */
	pushl	$0
	pushl	$0
	pushab	sa
	pushl	$30			/* SIGUSR1 */
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail

	pushl	$0			/* getpid() */
	pushl	$0
	movl	sp,ap
	chmk	$20
	movl	r0,r7

	movl	$6,r11
	clrl	caught
	pushl	$30			/* kill(pid, SIGUSR1) */
	pushl	r7
	pushl	$2
	movl	sp,ap
	chmk	$37
	jcs	fail
	tstl	caught
	jeql	fail			/* the handler must have run */

	movl	$6,r11
	bitl	$1,hflags		/* SS_ONSTACK, seen from inside */
	jeql	fail
	movl	$7,r11
	tstl	hinside			/* sp really was within the stack */
	jeql	fail
	movl	$8,r11
	cmpl	hperm,$1		/* EPERM from changing it while on it */
	jneq	fail

	/* --- 9: back in the main line, SS_ONSTACK is clear --- */
	movl	$9,r11
	pushab	oss
	pushl	$0
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	bitl	$1,oss+8
	jneq	fail

	/* --- 10: SS_DISABLE turns it off --- */
	movl	$10,r11
	movl	$0,ss
	movl	$0,ss+4
	movl	$4,ss+8			/* SS_DISABLE */
	pushl	$0
	pushab	ss
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	pushab	oss
	pushl	$0
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcs	fail
	bitl	$4,oss+8
	jeql	fail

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

	/* handler(signo, code, scp), running on the alternate stack.  Records
	 * what the alternate-stack state looks like from in here; the main line
	 * checks it afterwards, so a failure inside does not have to unwind. */
hdlr:	.word	0
	movl	$1,caught
	movl	sp,hsp

	pushab	hoss			/* sigaltstack(0, &hoss) */
	pushl	$0
	pushl	$2
	movl	sp,ap
	chmk	$281
	movl	hoss+8,hflags

	/* is sp inside [stk, stk+16384)? */
	movab	stk,r0
	cmpl	hsp,r0
	jlssu	1f
	addl2	$16384,r0
	cmpl	hsp,r0
	jgequ	1f
	movl	$1,hinside
1:
	/* changing the stack while standing on it must be refused */
	movab	stk2,hss
	movl	$16384,hss+4
	movl	$0,hss+8
	pushl	$0
	pushab	hss
	pushl	$2
	movl	sp,ap
	chmk	$281
	jcc	2f
	movl	r0,hperm		/* the errno it refused with */
2:	ret

	.data
al:	.long	0,0,0,0,0,0
sa:	.long	0,0,0,0,0,0
ss:	.long	0,0,0
oss:	.long	0,0,0
oss2:	.long	0,0,0
hss:	.long	0,0,0
hoss:	.long	0,0,0
caught:	.long	0
hflags:	.long	0
hinside: .long	0
hperm:	.long	0
hsp:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
	.align	2
stk:	.space	16384
stk2:	.space	16384
