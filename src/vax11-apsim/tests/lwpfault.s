/* Per-LWP isolation of the memory-fault state.
 *
 * apsim runs one host thread per guest LWP behind a GIL, and a blocking syscall
 * DROPS that GIL so a sibling can run.  Anything the fault machinery keeps
 * therefore has to be per-thread, exactly like the condition codes, SigDepth and
 * PreemptCtr already are.  The flag that says "a syscall is marshalling
 * arguments, so suppress the memory check" was process-wide, which meant:
 *
 *   worker LWP blocks in read()  ->  the flag stays set, GIL released
 *   main LWP runs guest code     ->  its wild pointers are NOT checked
 *
 * so one LWP sitting in any blocking call switched memory checking off for
 * every other LWP.  The recorded fault address was shared too, so a fault raised
 * by one thread could be reported against another.
 *
 * The probe: a worker LWP parks forever in a read on an empty pipe, and then
 * main dereferences a wild pointer.  Main must still die of SIGSEGV.  With the
 * shared flag it sails through and reaches the exit below, reporting 77.
 *
 * apsim reports an unhandled fatal guest signal s as exit 128+s, so the expected
 * outcome of the whole program is 139 (SIGSEGV).  Reaching either exit means the
 * check was suppressed.  Run with VAX11_UNIVERSE=netbsd.
 *
 * ucontext (vax,104B): flags@0, gregs@36 (pc@96, sp@92); _UC_CPU=0x04.
 * pipe2=453, read=3, _lwp_create=309.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	movl	$2,al			/* pipe2(&fds, 0) */
	movab	fds,al+4
	movl	$0,al+8
	chmk	$453
	jcs	bad

	movl	$0x04,uctx		/* worker start context */
	movab	worker,uctx+96
	movab	wstacktop,uctx+92
	movl	$3,al			/* _lwp_create(&uctx, 0, &wlid) */
	movab	uctx,al+4
	movl	$0,al+8
	movab	wlid,al+12
	chmk	$309
	jcs	bad

	/* Give the worker time to reach its blocking read.  Nothing ever writes
	 * the pipe, so once it is in there it stays, holding the syscall state
	 * for as long as we need. */
	movl	$200000,r6
1:	sobgtr	r6,1b

	/* Now dereference a wild pointer.  A real VAX faults; so must apsim, and
	 * the worker sitting in a syscall must not change that. */
	movl	$0x20000000,r7
	movl	(r7),r8

	/* Only reachable if the check was suppressed by the worker's syscall. */
	movl	$1,al
	movl	$77,al+4
	chmk	$1
	halt

bad:	movl	$1,al
	movl	$66,al+4
	chmk	$1
	halt

	/* worker: block forever reading a pipe nobody writes */
	/* An LWP entry point is NOT a procedure: _lwp_create starts execution at
	 * the address given, so a `.word 0` entry mask here would be executed as
	 * opcode 0x00 -- halt -- before the first instruction. */
worker:	movab	wal,ap
1:	movl	$3,wal			/* re-issue forever, so the worker is always
					 * either inside the read or on its way back
					 * into it -- it must never fall through */
	movl	fds,wal+4		/* fds[0] = read end */
	movab	rbuf,wal+8
	movl	$1,wal+12
	chmk	$3
	jbr	1b

	.data
al:	.long	0,0,0,0,0
wal:	.long	0,0,0,0,0
uctx:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
fds:	.long	0,0
wlid:	.long	0
rbuf:	.long	0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
wstacktop:
	.long	0
