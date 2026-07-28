/* A guest access to an address that does not exist must fault.
 *
 * apsim's memory model read ANY address as zero and allocated on ANY write, so
 * a wild pointer silently "worked".  Two consequences:
 *
 *   - the SIGSEGV a real VAX delivers never happened, so apsim hid exactly the
 *     crash you run it (and its gdb channel) to reproduce;
 *   - a runaway loop turned the 4 GB address space into host memory one page at
 *     a time -- 20000 wild writes cost 80 MB of host RSS, and nothing stopped it
 *     short of the whole space.
 *
 * A first touch of a page nothing accounts for is now SIGSEGV.  Legitimate
 * demand-zero memory is unaffected: the image and heap below the break, the
 * stack, the anonymous-mmap arena, SysV segments, and anything already mapped.
 *
 * Faults (each in a forked child, which must die from SIGSEGV -> exit 139):
 *   0  read  a wild address in the hole between the heap and the mmap arena
 *   1  write a wild address there
 *
 * In-line checks that must NOT fault (the whole risk of this change):
 *   2  bss far from any initialised data reads back as zero, then holds a value
 *   3  the stack can be grown well below sp and used
 *   4  a wild pointer in a SYSCALL argument is EFAULT, not a signal and not a
 *      silent transfer of whatever happened to be there
 *   5  a valid buffer in the same call still works (no false positive)
 *   6  the faulting instruction did NOT execute, and IS restartable.  A VAX
 *      memory-management fault is a fault, which is defined by leaving the
 *      machine as if the instruction had not begun.  apsim used to notice the
 *      bad address only AFTER running the instruction body, so `movl (r6)+,dst'
 *      with a wild r6 stored a garbage value through a perfectly valid dst and
 *      left r6 bumped -- the signal was right, everything around it was not.
 *      Checked with a handler, since it needs to survive the fault.
 *
 * apsim reports an unhandled fatal guest signal s as exit 128+s, so SIGSEGV(11)
 * is 139.  r11 holds the case id; on failure it becomes the exit code (offset by
 * 20 for a fault case that did not fault).  Prints exactly "ok".
 * Run with VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap
	clrl	r6			/* fault case index 0..1 */

loop:	movl	r6,r11
	pushl	$0			/* fork(): r1 = 0 parent / 1 child */
	movl	sp,ap
	chmk	$2
	jcs	err
	tstl	r1
	jneq	child

	pushl	$0			/* wait4(-1,&st,0,0) */
	pushl	$0
	pushab	st
	pushl	$-1
	pushl	$4
	movl	sp,ap
	chmk	$449
	jcs	err

	movl	st,r4			/* exit code = bits 15:8 of the status */
	ashl	$-8,r4,r4
	bicl2	$0xffffff00,r4
	cmpl	r4,$139			/* 128 + SIGSEGV(11) */
	jneq	bad

	incl	r6
	cmpl	r6,$2
	jlss	loop

	/* --- 2: bss is demand-zero and writable, and must NOT fault --- */
	movl	$2,r11
	tstl	bigbss			/* first touch: reads as zero */
	jneq	fail
	tstl	bigbss+16000		/* far from anything initialised */
	jneq	fail
	movl	$0x5a5a5a5a,bigbss+16000
	cmpl	bigbss+16000,$0x5a5a5a5a
	jneq	fail

	/* --- 3: the stack can be grown a long way below sp and used --- */
	movl	$3,r11
	movl	sp,r7			/* save */
	subl2	$60000,sp
	movl	$0x1234abcd,(sp)
	cmpl	(sp),$0x1234abcd
	jneq	fail
	movl	r7,sp			/* restore before any syscall */

	/* --- 4: a wild pointer in a SYSCALL argument is EFAULT, not a signal ---
	 * A kernel reports a bad address handed to a syscall through errno; it
	 * does not kill the process, and it must not quietly transfer whatever
	 * happens to be there.  apsim used to write 8 bytes of nothing and
	 * report success. */
	movl	$4,r11
	pushl	$8
	pushl	$0x20000000		/* wild source buffer */
	pushl	$2
	pushl	$3
	movl	sp,ap
	chmk	$4			/* write(2, wild, 8) */
	jcc	fail			/* must FAIL */
	cmpl	r0,$14			/* EFAULT */
	jneq	fail

	/* --- 5: a VALID buffer in the same call still works (no false positive) */
	movl	$5,r11
	pushl	$3
	pushab	okmsg
	pushl	$2
	pushl	$3
	movl	sp,ap
	chmk	$4
	jcs	fail
	cmpl	r0,$3			/* all three bytes accepted */
	jneq	fail

	/* --- 6: a faulting instruction leaves nothing behind --- */
	movl	$6,r11
	movab	segv,sa			/* sigaction(SIGSEGV, &sa, 0, 0, 0) */
	movl	$0,sa+4
	movl	$0,sa+8
	movl	$0,sa+12
	movl	$0,sa+16
	movl	$0,sa+20
	pushl	$0			/* vers != 3 -> synthetic 4.2 delivery */
	pushl	$0
	pushl	$0
	pushab	sa
	pushl	$11
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	fail

	movl	$0x5a5a5a5a,dst		/* a sentinel the instruction must not touch */
	movl	$0x20000000,r6		/* the hole again */
	movl	r6,r7			/* ...and what r6 must still be after */
	movab	1f,resume
	jsb	wild			/* movl (r6)+,dst -- source is unmapped */
1:	tstl	caught
	jeql	fail			/* it must have faulted at all */
	cmpl	dst,$0x5a5a5a5a
	jneq	fail			/* nothing stored through the valid dest */
	cmpl	r6,r7
	jneq	fail			/* and the autoincrement was rolled back */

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

	/* `movl (r6)+,dst', hand-encoded so the source stays autoincrement and
	 * the destination stays absolute -- exactly the shape that used to store
	 * a garbage longword through a valid address.  d0 86 <abs> */
wild:	.byte	0xd0, 0x86, 0x9f
	.long	dst
	rsb

	/* handler(signo, code, scp): a FAULT, so the saved PC (scp+20) is still
	 * on the instruction; move it past. */
segv:	.word	0
	movl	$1,caught
	movl	12(ap),r0
	movl	resume,20(r0)
	ret

	/* child: touch a wild address; it must not return */
child:	movl	$0x20000000,r8		/* the hole: above the break, below the
					 * mmap arena at 0x40000000 */
	tstl	r6
	jneq	1f
	movl	(r8),r9			/* case 0: wild READ */
	halt
1:	movl	$1,(r8)			/* case 1: wild WRITE */
	halt

bad:	addl2	$20,r11			/* case index + 20 = "case N did not fault" */
err:
fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0,0
sa:	.long	0,0,0,0,0,0
caught:	.long	0
resume:	.long	0
dst:	.long	0
st:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
	.align	2
bigbss:	.space	20000
