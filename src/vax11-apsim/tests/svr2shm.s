/* SVR2 shared-memory probe: genuine CROSS-PROCESS sharing, no inheritance.
 *
 *   parent: shmget(IPC_PRIVATE, 4096, IPC_CREAT|0600); fork
 *   child:  shmat by id (a fresh attachment, not inherited memory),
 *           write two markers, shmdt, exit 7
 *   parent: wait; shmat by id; assert BOTH markers are the child's values;
 *           shmdt; IPC_RMID; print "ok"
 *
 * The child detaches before the parent attaches, so the bytes can only
 * have traveled through the host SysV segment the guest page-table points
 * into -- copy-on-write inheritance cannot produce this result.
 *
 * shmsys(52) dispatch (SVR2 shm.c): calls[] = {shmat, shmctl, shmdt, shmget}.
 */
	.text
	.globl	_main
_main:
	.word	0
	/* shmget(IPC_PRIVATE=0, 4096, IPC_CREAT|0600=0x380) : shmsys(3,...) */
	pushl	$0x380
	pushl	$4096
	pushl	$0
	pushl	$3
	pushl	$4
	movl	sp,ap
	chmk	$52
	jcs	fail
	movl	r0,shmid

	chmk	$2			/* fork() */
	jcs	fail
	tstl	r1
	jneq	child			/* r1==1 -> child */

	/* parent: wait for the child (retry on EINTR like real code) */
wl:	chmk	$7
	jcc	wd
	cmpl	r0,$4
	jeql	wl
	jbr	fail
wd:
	/* shmat(shmid, 0, 0) : shmsys(0, shmid, addr, flg) */
	pushl	$0
	pushl	$0
	pushl	shmid
	pushl	$0
	pushl	$4
	movl	sp,ap
	chmk	$52
	jcs	fail
	movl	r0,r7			/* attach address */
	cmpl	(r7),$0x1234c0de	/* the child's first marker */
	jneq	fail
	cmpl	4(r7),$0x5ea5c0de	/* and its second */
	jneq	fail
	/* shmdt(addr) : shmsys(2, addr) */
	pushl	r7
	pushl	$2
	pushl	$2
	movl	sp,ap
	chmk	$52
	jcs	fail
	/* IPC_RMID : shmsys(1, shmid, 0, 0) */
	pushl	$0
	pushl	$0
	pushl	shmid
	pushl	$1
	pushl	$4
	movl	sp,ap
	chmk	$52
	jcs	fail
	pushl	$3			/* write(1, "ok\n", 3) */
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
	chmk	$1
	halt

child:	/* attach by id and write through the fresh attachment */
	pushl	$0
	pushl	$0
	pushl	shmid
	pushl	$0
	pushl	$4
	movl	sp,ap
	chmk	$52
	jcs	cfail
	movl	r0,r7
	movl	$0x1234c0de,(r7)
	movl	$0x5ea5c0de,4(r7)
	pushl	r7			/* shmdt: prove no inherited mapping remains */
	pushl	$2
	pushl	$2
	movl	sp,ap
	chmk	$52
	jcs	cfail
	pushl	$7			/* exit(7) */
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
cfail:	pushl	$9
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

shmid:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
