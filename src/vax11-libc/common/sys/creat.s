# C library -- creat.  OpenBSD (__univ 201-202) dropped the creat(2) syscall and
# reused its number (8) for __tfork, so there we synthesize creat via open(2) with
# O_WRONLY|O_CREAT|O_TRUNC (0x601).  Every other universe -- the BSD lineage AND
# NetBSD (>=210, which KEPT creat at 8) -- uses the real chmk $creat.  Dispatch on
# __univ before the trap, the same way fork/setjmp do.

	.set	creat,8
	.set	open,5
.globl	_creat
.globl	cerror

	.align	1
_creat:
	.word	0x0000
	cmpl	___univ,$201
	blss	Lclassic		# < 201: BSD lineage -> chmk $creat
	cmpl	___univ,$203
	bgeq	Lclassic		# >= 203 (NetBSD): kept creat at 8
	# 201-202: OpenBSD -- open(path, O_WRONLY|O_CREAT|O_TRUNC, mode)
	pushl	8(ap)			# mode   (arg3)
	pushl	$0x601			# flags  (arg2)
	pushl	4(ap)			# path   (arg1)
	pushl	$3
	movl	sp,ap
	chmk	$open
	bcc	Lok
	jmp	cerror
Lclassic:
	chmk	$creat			# classic creat(path, mode)
	bcc	Lok
	jmp	cerror
Lok:
	ret
