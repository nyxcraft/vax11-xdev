	.text
	.globl	_main
_main:
	.word	0
	/* ssig(19=SIGCONT, oncont) -- install a continue handler (one-shot 4.1) */
	pushl	$oncont
	pushl	$19
	pushl	$2
	movl	sp,ap
	chmk	$48
	/* write(1, "R", 1) -- tell the harness we're set up (foreground, running) */
	pushl	$1
	movab	rdy,r0
	pushl	r0
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	/* spin until the CONT handler sets flag.  A busy loop keeps the emulator
	   executing so it checks for pending signals every instruction; SIGTSTP
	   (SIG_DFL) will stop us here, SIGCONT resumes and runs oncont. */
spin:	tstl	flag
	jeql	spin
	clrl	r0
	pushl	r0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
oncont:	.word	0
	movl	$1,flag
	ret
rdy:	.byte	82			/* 'R' */
flag:	.long	0
