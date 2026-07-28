# C library -- wait.  Universal across universes.
#
# pid = wait(0);  or  pid = wait(&status);
#   pid == -1 on error; status, if a pointer was given, is r1.
#
# Only the NUMBER moved: wait is 7 through 4.1BSD and 84 from 4.2 on (the big
# renumbering).  The status handling -- r1 into *4(ap) -- is 4.3's verbatim and
# 32V's verbatim; they are the same.  So this is not two routines like fork or
# longjmp, just a number chosen on __univ (the era id ld stamped, in ___univ)
# before the trap, so chmk's carry is the one the error check sees.

	.set	wait,7			# the historical name; 4.2+ overrides below
.globl	_wait
.globl	cerror

	.align	1
_wait:
	.word	0x0000
	cmpl	___univ,$42
	blss	Lold			# __univ < 42: wait is 7
	chmk	$84
	brb	Ldone
Lold:
	chmk	$wait
Ldone:
	bcc	noerror
	jmp	cerror
noerror:
	tstl	4(ap)		# status desired?
	beql	nostatus	# no
	movl	r1,*4(ap)	# store child's status
nostatus:
	ret
