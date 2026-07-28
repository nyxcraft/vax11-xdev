# C library -- fork.  Universal across universes.
#
# fork returns twice: the kernel comes back with the carry bit for error, r0 the
# pid, and r1 flagging which process this is.  The stub reads r1 to hand the
# child a 0.  32V and 3BSD wrote that test differently -- 32V branches on r1
# being nonzero BEFORE checking carry (and tstl clears carry, so its cerror path
# is reached only when r1 is nonzero); 3BSD checks carry first, then tests r1's
# low bit with jlbc.  Under apsim the two are equivalent, but the source moved,
# so we keep both and select on __univ (the era id ld stamped, in ___univ)
# BEFORE the trap, so each path is its era's verbatim chmk-and-branch and the
# carry chmk sets is the one tested.  < 30 is 32V/V7, >= 30 is 3BSD and later.
# See docs/libc-universe-design.md.

	.set	fork,2
.globl	_fork
.globl	cerror

	.align	1
_fork:
	.word	0x0000
	cmpl	___univ,$30
	blss	Lv7			# __univ < 30 (v7=7): 32V's original
#
# 3BSD and later, verbatim:
#
	chmk	$fork
	bcc	Lbok
	jmp	cerror
Lbok:
	jlbc	r1,Lbpar		# low bit clear -> parent
	clrl	r0			# signify child
Lbpar:
	ret
#
# 32V / V7, verbatim:
#
Lv7:
	chmk	$fork
	tstl	r1			# child process ?
	bneq	Lvchild			# yes
	bcc	Lvpar			# if c-bit not set, fork ok
	jmp	cerror
Lvchild:
	clrl	r0
Lvpar:
	ret
