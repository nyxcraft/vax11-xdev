# C library -- setjmp, longjmp

#	longjmp(a,v)
# will generate a "return(v)" from
# the last call to
#	setjmp(a)
# by restoring r6-pc from 'a'
# and doing a return.
#

.globl	_setjmp
.globl	_longjmp

	.align	1
_setjmp:
	.word	0x0000
	movl	4(ap),r0
	movq	r6,(r0)+
	movq	r8,(r0)+
	movq	r10,(r0)+
	movq	8(fp),(r0)+		# ap, fp
	movab	8(ap),(r0)+		# sp
	movl	16(fp),(r0)		# pc
	clrl	r0
	ret

	.align	1
# Vendored fix: 32V shipped a longjmp that read the value arg from 8(ap) AFTER
# `movq (r1)+,r12' had already restored ap (r12) and fp (r13) from the buffer --
# so it read the caller's argument area, not v, and every longjmp returned the
# same garbage.  3BSD corrected this by reading v first; do the same.
_longjmp:
	.word	0x0000
	movl	8(ap),r0		#  v -- read BEFORE ap is restored below
	movl	4(ap),r1
	movq	(r1)+,r6
	movq	(r1)+,r8
	movq	(r1)+,r10
	movq	(r1)+,r12		#  ap, fp
	movl	(r1)+,sp
	tstl	r0
	bneq	L1
	movzbl	$1,r0
L1:
	jmp	*(r1)
