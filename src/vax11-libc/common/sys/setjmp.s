# C library -- setjmp, longjmp.  Universal across universes.
#
# setjmp is one routine: the jmp_buf layout (r6-r11, ap, fp, sp, pc) never
# changed.  longjmp did.  32V/V7 read the value argument AFTER restoring the
# saved registers -- and `movq (r1)+,r12' reloads r12==ap, so the following
# `movl 8(ap),r0' reads argument 2 of the SETJMP caller's frame instead of
# longjmp's own: garbage.  3BSD moved the read ahead of the restore and fixed
# it.  We keep both and select on __univ (the era id ld stamped, in ___univ):
# under v7 longjmp is authentically broken, under 3BSD and later it works.  The
# divergence is the point -- see docs/libc-universe-design.md.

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
_longjmp:
	.word	0x0000
	cmpl	___univ,$30
	blss	Lv7			# __univ < 30 (v7=7): the shipped bug
#
# 3BSD and later -- value read BEFORE the restore clobbers ap:
#
	movl	8(ap),r0  #  return(v)
	movl	4(ap),r1
	movq	(r1)+,r6
	movq	(r1)+,r8
	movq	(r1)+,r10
	movq	(r1)+,r12
	movl	(r1)+,sp
	tstl	r0
	bneq	Lb1
	movzbl	$1,r0
Lb1:
	jmp	*(r1)
#
# 32V / V7 -- value read AFTER the restore; movq (r1)+,r12 has already reloaded
# ap, so movl 8(ap),r0 takes the wrong frame's second argument.  Verbatim.
#
Lv7:
	movl	4(ap),r1
	movq	(r1)+,r6
	movq	(r1)+,r8
	movq	(r1)+,r10
	movq	(r1)+,r12
	movl	(r1)+,sp
	movl	8(ap),r0  #  return(v)
	bneq	Lv1
	movzbl	$1,r0
Lv1:
	jmp	*(r1)
