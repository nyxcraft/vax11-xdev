/* ptrace phase-1 acceptance probe (opt-in APSIM_PTRACE=1).
 *
 * One binary that debugs itself: fork() -> the child declares PT_TRACE_ME
 * and hits a `bpt`, trapping into a trace-stop; the parent (tracer) then
 * exercises the whole channel against its stopped child:
 *
 *   wait          -> WIFSTOPPED, stop signal SIGTRAP(5)
 *   PT_GETREGS    -> r6 == 0xcafe   (cross-process register read)
 *   PT_READ_D     -> marker word    (cross-process memory read)
 *   PT_WRITE_D    -> plant 0xf00d in the child's `flag`
 *   PT_SETREGS    -> set the child's r7 = 0x1234
 *   PT_STEP x2    -> two single steps; pc advances by exactly one byte (nop)
 *   PT_CONTINUE   -> child verifies r7 and flag, exits 0
 *   wait          -> WIFEXITED, status 0
 *
 * Because the tracee serves its OWN memory and registers, none of this
 * touches another address space -- READ/WRITE/GETREGS/SETREGS/STEP are
 * local ops relayed over the debug socket.  Labels resolve to the same
 * guest VA in both processes, so the tracer names the child's `marker`
 * and `flag` directly.  Prints "ok" and exits 0; exits 1 on any mismatch.
 *
 * Syscalls go through a static arg list at `al` (chmk does not pop pushed
 * args -- a subroutine that rsb'd over them would return into garbage),
 * so every call fills al and points ap at it.  struct reg (vax): r0..r11,
 * ap, fp, sp, pc, psl = 17 longs; r6 @ +24, r7 @ +28, pc @ +60.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap			/* ap always points at the static arg list */

	movl	$0,al			/* fork(): 0 args */
	chmk	$2
	jcs	fail
	tstl	r1
	jneq	tracee			/* r1==1 -> child = tracee */

	/* ============ tracer (parent) ============ */
	movl	r0,cpid

	jsb	dowait			/* first trace-stop (the child's bpt) */
	cmpl	r2,$0177		/* stopped? */
	jneq	fail
	cmpl	r3,$5			/* SIGTRAP */
	jneq	fail

	movab	regbuf,r0		/* PT_GETREGS(cpid, regbuf, 0) */
	movl	$33,r1
	jsb	ptr
	cmpl	regbuf+24,$0xcafe	/* child's r6 */
	jneq	fail

	movab	marker,r0		/* PT_READ_D(cpid, &marker, 0) -> r0=word */
	movl	$2,r1
	jsb	ptr
	cmpl	r0,$0x1234abcd
	jneq	fail

	movab	flag,r0			/* PT_WRITE_D(cpid, &flag, 0xf00d) */
	movl	$5,r1
	movl	$0x0000f00d,r2
	jsb	ptrw
	jcs	fail

	/* PT_IO bulk read: {PIOD_READ_D=1, offs=&marker, addr=&iobuf, len=4} */
	movl	$1,iodesc
	movab	marker,iodesc+4
	movab	iobuf,iodesc+8
	movl	$4,iodesc+12
	movab	iodesc,r0
	movl	$11,r1			/* PT_IO */
	jsb	ptr
	cmpl	iobuf,$0x1234abcd	/* the same word, via bulk transfer */
	jneq	fail

	/* PT_IO bulk write: {PIOD_WRITE_D=2, offs=&flag2, addr=&iosrc, len=4} */
	movl	$0x0000beef,iosrc
	movl	$2,iodesc
	movab	flag2,iodesc+4
	movab	iosrc,iodesc+8
	movl	$4,iodesc+12
	movab	iodesc,r0
	movl	$11,r1
	jsb	ptr

	movl	$0x1234,regbuf+28	/* PT_SETREGS: child r7 = 0x1234 */
	movab	regbuf,r0
	movl	$34,r1
	jsb	ptr

	jsb	dostep			/* PT_STEP #1 */
	jsb	dowait
	cmpl	r2,$0177
	jneq	fail
	movab	regbuf,r0		/* GETREGS -> pcA in r8 */
	movl	$33,r1
	jsb	ptr
	movl	regbuf+60,r8

	jsb	dostep			/* PT_STEP #2 */
	jsb	dowait
	cmpl	r2,$0177
	jneq	fail
	movab	regbuf,r0		/* GETREGS -> pcB in r9 */
	movl	$33,r1
	jsb	ptr
	movl	regbuf+60,r9
	subl3	r8,r9,r0		/* pcB - pcA == 1 (one nop byte) */
	cmpl	r0,$1
	jneq	fail

	movl	$7,al			/* PT_CONTINUE(cpid, 1, 0) */
	movl	$7,al+4
	movl	cpid,al+8
	movl	$1,al+12
	movl	$0,al+16
	chmk	$26
	jcs	fail

	jsb	dowait			/* child exits 0 */
	tstl	r2			/* low byte 0 => exited */
	jneq	fail
	tstl	r3			/* exit code 0 */
	jneq	fail

	movl	$3,al			/* write(1,"ok\n",3) */
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	texit
fail:	movl	$1,r0
texit:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	/* --- helpers (ap is kept pointing at `al` throughout) --- */
	/* ptr: ptrace(request=r1, cpid, addr=r0, 0) -> word in r0 */
ptr:	movl	$4,al
	movl	r1,al+4
	movl	cpid,al+8
	movl	r0,al+12
	movl	$0,al+16
	chmk	$26
	jcs	fail
	rsb
	/* ptrw: ptrace(request=r1, cpid, addr=r0, data=r2) */
ptrw:	movl	$4,al
	movl	r1,al+4
	movl	cpid,al+8
	movl	r0,al+12
	movl	r2,al+16
	chmk	$26
	rsb
	/* dostep: PT_STEP(cpid, 1, 0) */
dostep:	movl	$4,al
	movl	$32,al+4
	movl	cpid,al+8
	movl	$1,al+12
	movl	$0,al+16
	chmk	$26
	jcs	fail
	rsb
	/* dowait: wait -> r0=pid r1=status; r2=low byte, r3=high byte (sig/code) */
dowait:	movl	$0,al
	chmk	$7
	jcc	dw1
	cmpl	r0,$4			/* EINTR? */
	jeql	dowait
	jbr	fail
dw1:	bicl3	$0xffffff00,r1,r2
	extzv	$8,$8,r1,r3
	rsb

	/* ============ tracee (child) ============ */
tracee:	movl	$0,al			/* PT_TRACE_ME: ptrace(0,0,0,0) */
	movl	$0,al+4
	movl	$0,al+8
	movl	$0,al+12
	movl	$0,al+16
	movl	$4,al
	chmk	$26
	movl	$0xcafe,r6		/* known register for the tracer's GETREGS */
	movl	$0x1234abcd,marker	/* known data word */
	bpt				/* FIRST trace-stop (SIGTRAP) */
	nop				/* STEP target A */
	nop				/* STEP target B */
	cmpl	r7,$0x1234		/* tracer's SETREGS took effect? */
	jneq	cfail
	cmpl	flag,$0x0000f00d	/* tracer's WRITE_D took effect? */
	jneq	cfail
	cmpl	flag2,$0x0000beef	/* tracer's PT_IO write took effect? */
	jneq	cfail
	clrl	r0
	jbr	cexit
cfail:	movl	$1,r0
cexit:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0		/* syscall arg list: count + up to 4 args */
cpid:	.long	0
marker:	.long	0
flag:	.long	0
flag2:	.long	0
iodesc:	.long	0,0,0,0			/* struct ptrace_io_desc: op, offs, addr, len */
iobuf:	.long	0
iosrc:	.long	0
regbuf:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
