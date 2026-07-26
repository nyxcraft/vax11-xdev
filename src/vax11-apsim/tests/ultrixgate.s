/* The Ultrix-gated syscall numbers must stay refused under every OTHER
 * personality.  This is the negative half of ultrix.s, and the numbers say why
 * it is worth having: of the 21 calls apsim answers for Ultrix, SIXTEEN mean
 * something different somewhere else in the table docs/syscalls/numbers.tsv
 * collects.  A few, with what the other side does with the number:
 *
 *      151  msgctl        vs 4.3BSD-Quasijarus sigemu
 *      156  semget        vs 4.4BSD getdirentries
 *      157  semop         vs 4.4BSD statfs
 *      158  uname         vs 4.3BSD-Reno onward, fstatfs
 *      161  lockf         vs 4.3BSD-Reno onward, getfh
 *      164  getdirentries vs NetBSD compat_09_ouname
 *      171  sigpending    vs Reno/Net2/4.4 shmsys
 *
 * Answering one of these for a guest that is not an Ultrix guest would not
 * fail loudly -- it would do a plausible wrong thing with arguments meant for
 * another call entirely.  So each must come back ENOSYS with nothing done.
 *
 * Runs under a NON-Ultrix personality (run.sh uses 4.3).  r11 holds a small
 * check id -- 1=msgget(152) 2=lockf(161) 3=sigpending(171) 4=setsysinfo(257)
 * -- and becomes the exit code on failure.  Small ids, not the syscall numbers
 * themselves: exit status is eight bits, so an id of 257 would leave the shell
 * and would report 1.  Prints exactly "ok".
 */
	.text
	.globl	_main
_main:	.word	0
	movab	al,ap
	movl	$1,r11
	movl	$2,al
	movl	$0,al+4
	movl	$0x380,al+8
	chmk	$152
	jcc	fail
	movl	$2,r11
	movl	$3,al
	movl	$0,al+4
	movl	$1,al+8
	movl	$0,al+12
	chmk	$161
	jcc	fail
	movl	$3,r11
	movl	$1,al
	movab	sset,al+4
	chmk	$171
	jcc	fail
	movl	$4,r11
	movl	$5,al
	movl	$1,al+4
	chmk	$257
	jcc	fail
	pushl	$3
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
	.data
al:	.long	0,0,0,0,0,0
sset:	.long	0
okmsg:	.byte	111,107,10
