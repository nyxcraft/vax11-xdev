	.text
	.globl	_main
_main:
	.word	0
	/* readiness handshake: the child SIGALRMs us once its SIGCONT handler
	 * and process group are in place.  Without it, a fast ^Z can stop the
	 * child BEFORE it installs the handler; the later SIGCONT is then taken
	 * with the default (ignore) disposition, flag never gets set, and both
	 * sides deadlock -- on real hardware just the same. */
	pushl	$onalrm
	pushl	$14
	pushl	$2
	movl	sp,ap
	chmk	$48
	chmk	$2			/* fork() */
	tstl	r1
	jneq	child			/* r1==1 -> child (the job) */

	/* ================= parent (the shell) ================= */
	movl	r0,cpid			/* child pid */
	/* ignore SIGTTOU/SIGTTIN/SIGTSTP while we drive the terminal (as csh does) */
	pushl	$1
	pushl	$22
	pushl	$2
	movl	sp,ap
	chmk	$48
	pushl	$1
	pushl	$21
	pushl	$2
	movl	sp,ap
	chmk	$48
	pushl	$1
	pushl	$18
	pushl	$2
	movl	sp,ap
	chmk	$48
	/* setpgid(cpid, cpid) -- race-safe: put the job in its own group */
	pushl	cpid
	pushl	cpid
	pushl	$2
	movl	sp,ap
	chmk	$82
	/* tcsetpgrp(0, cpid): ioctl(0, TIOCSPGRP, &cpid) -- hand the job the tty.
	   We are the foreground group at this instant, so this is allowed. */
	movab	cpid,r0
	pushl	r0
	pushl	$0x7476
	pushl	$0
	pushl	$3
	movl	sp,ap
	chmk	$54
	jcs	sfail
	/* wait for the child's ready SIGALRM before inviting the ^Z */
pw:	tstl	pready
	jeql	pw
	/* write "R": job is grouped, foreground and stop-ready; send ^Z */
	pushl	$1
	movab	rdy,r0
	pushl	r0
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	/* wait3(&status, WUNTRACED, &rus) -- all condition codes set selects wait3.
	   Retry on EINTR: forwarded signals now interrupt blocking syscalls (no
	   SA_RESTART), exactly as on real Unix, so a robust waiter must loop. */
wl1:	movab	rus,r1
	movl	$2,r0
	bispsw	$0xf
	chmk	$84
	jcc	wd1			/* no carry -> got the child */
	cmpl	r0,$4			/* EINTR? */
	jeql	wl1			/* yes: retry */
	jbr	sfail
wd1:	movl	r1,r2			/* status */
	bicl2	$0xffffff00,r2		/* low byte */
	cmpl	r2,$0177		/* 0177 => child stopped */
	jneq	sfail
	/* fg/continue: SIGCONT to the job */
	pushl	$19
	pushl	cpid
	pushl	$2
	movl	sp,ap
	chmk	$37
	jcs	sfail
	/* plain wait for the job to finish (condition codes not all set) */
wl2:	clrl	r0
	chmk	$84
	jcc	wd2
	cmpl	r0,$4			/* EINTR: retry */
	jeql	wl2
	jbr	sfail
wd2:	tstl	r1			/* clean exit(0) => status 0 */
	jneq	sfail
	clrl	r0
	jbr	sexit
sfail:	movl	$1,r0
sexit:	pushl	r0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* ================= child (the job) ================= */
child:	/* install a SIGCONT handler so we can exit cleanly once resumed */
	movl	r0,ppid			/* fork handed us the parent pid in r0 */
	pushl	$oncont
	pushl	$19
	pushl	$2
	movl	sp,ap
	chmk	$48
	/* setpgid(0,0) -- own new group (matches the parent's setpgid) */
	pushl	$0
	pushl	$0
	pushl	$2
	movl	sp,ap
	chmk	$82
	/* kill(ppid, SIGALRM): handler + pgrp in place, safe to be stopped */
	pushl	$14
	pushl	ppid
	pushl	$2
	movl	sp,ap
	chmk	$37
	/* run in the foreground until ^Z stops us, then SIGCONT -> oncont -> exit */
cspin:	tstl	flag
	jeql	cspin
	clrl	r0
	pushl	r0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

oncont:	.word	0
	movl	$1,flag
	ret
onalrm:	.word	0
	movl	$1,pready
	ret
cpid:	.long	0
ppid:	.long	0
rus:	.long	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
rdy:	.byte	82
	.byte	0,0,0
flag:	.long	0
pready:	.long	0
