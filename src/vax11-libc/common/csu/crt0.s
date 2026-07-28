# C runtime startoff -- universal across universes.
#
# One addition over the historical crt0: it copies the linker's __univ era flag
# (an absolute symbol vax11-ld defines from --universe) into a data cell the C
# library reads to dispatch the few calls whose ABI moved between UNIX releases.
# `$__univ' is the linker's value (the era id); `___univ' is the C variable
# `__univ' the library sees.  Everything else is the shipped startup verbatim.

	.set	exit,1
.globl	_exit
.globl	start
.globl	_main
.globl	_environ
.globl	___univ

#
#	C language startup routine

start:
	.word	0x0000
	movl	$__univ,___univ  #  stamp the era id where the libc can read it
	subl2	$8,sp
	movl	8(sp),(sp)  #  argc
	movab	12(sp),r0
	movl	r0,4(sp)  #  argv
L1:
	tstl	(r0)+  #  null args term ?
	bneq	L1
	cmpl	r0,*4(sp)  #  end of 'env' or 'argv' ?
	blss	L2
	tstl	-(r0)  # envp's are in list
L2:
	movl	r0,8(sp)  #  env
	movl	r0,_environ  #  indir is 0 if no env ; not 0 if env
	calls	$3,_main
	pushl	r0
	calls	$1,_exit
	chmk	$exit
#
	.data
_environ:	.space	4
___univ:	.long	0
