/* LWP green-thread probe (NetBSD personality): raw _lwp_create/_lwp_exit/
 * _lwp_wait, no libpthread.
 *
 *   main builds a start ucontext (pc=worker, sp=wstack) and _lwp_create's it;
 *   main _lwp_wait's -- with no zombie yet it parks, so the scheduler runs the
 *   worker; the worker writes a shared word and _lwp_exit's, which wakes main;
 *   main resumes, checks *departed == the new lid and the shared word.
 *
 * The two LWPs share ONE guest address space (one page table), so the
 * worker's store is visible to main with no copy -- threads share memory for
 * free.  Prints "ok", exits 0; exits 1 on mismatch.
 *
 * ucontext (vax, 104 bytes): flags@0, mcontext gregs @36 = r0-r11, ap(@84),
 * fp(@88), sp(@92), pc(@96), psl(@100).  _UC_CPU = 0x04.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* build the worker start context */
	movl	$0x04,uctx		/* uc_flags = _UC_CPU */
	movab	worker,uctx+96		/* greg pc */
	movab	wstacktop,uctx+92	/* greg sp */

	/* _lwp_create(&uctx, 0, &newlid) : syscall 309 */
	movl	$3,al
	movab	uctx,al+4
	movl	$0,al+8
	movab	newlid,al+12
	chmk	$309
	jcs	fail

	/* _lwp_wait(0, &departed) : syscall 312 -- blocks; scheduler runs worker */
	movl	$2,al
	movl	$0,al+4
	movab	departed,al+8
	chmk	$312
	jcs	fail

	movl	departed,r0		/* the LWP that exited == the one we created */
	cmpl	r0,newlid
	jneq	fail
	cmpl	shared,$0xabcd1234	/* the worker's store, seen through shared memory */
	jneq	fail

	movl	$3,al			/* write(1,"ok\n",3) */
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	$1,r0
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	/* worker LWP: entered with pc=worker, sp=wstacktop, ap=0 */
worker:	movab	wal,ap
	movl	$0xabcd1234,shared	/* store into shared guest memory */
	movl	$0,wal			/* _lwp_exit() : syscall 310, no args */
	chmk	$310
	halt

	.data
al:	.long	0,0,0,0,0
wal:	.long	0,0
uctx:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0	/* 104 bytes */
newlid:	.long	0
departed:.long	0
shared:	.long	0
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0		/* worker stack (grows down) */
	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
wstacktop:
	.long	0
okmsg:	.byte	111,107,10
	.byte	0
