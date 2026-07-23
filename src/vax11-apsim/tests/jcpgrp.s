	.text
	.globl	_main
_main:
	.word	0
	/* mypg = getpgrp(0) */
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$81
	jcs	fail
	movl	r0,mypg
	/* ioctl(0, TIOCSPGRP=0x7476, &mypg) -- set tty foreground group */
	movab	mypg,r0
	pushl	r0
	pushl	$0x7476
	pushl	$0
	pushl	$3
	movl	sp,ap
	chmk	$54
	jcs	fail
	/* ioctl(0, TIOCGPGRP=0x7477, &got) -- read it back */
	movab	got,r0
	pushl	r0
	pushl	$0x7477
	pushl	$0
	pushl	$3
	movl	sp,ap
	chmk	$54
	jcs	fail
	movl	got,r0
	cmpl	r0,mypg
	jneq	fail
	clrl	r0
	jbr	ex
fail:	movl	$1,r0
ex:	pushl	r0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
mypg:	.long	0
got:	.long	0
