# C library -- signal.  Both OpenBSD and NetBSD dropped the signal(2) syscall
# (number 48 became sigprocmask); signal(3) is a libc wrapper over sigaction.
# The two use DIFFERENT sigaction syscalls and struct shapes, so dispatch on the
# __univ id the linker stamped:
#   __univ >= 210  NetBSD: __sigaction_sigtramp(340) with a 24-byte struct
#                  sigaction{handler@0, sigset_t mask@4 (16B), flags@20}; pass
#                  tramp=0/vers=0 so apsim uses its synthetic delivery path.
#   __univ 201-202 OpenBSD: sigaction(46) with a 12-byte {handler,mask,flags}.
#   __univ <  201  the BSD lineage keeps the real chmk $signal.
# signal() returns the old handler; we do not fetch oact, so return 0 there.

	.set	signal,48
	.set	sigaction,46
	.set	nbsigaction,340
.globl	_signal
.globl	cerror

	.align	1
_signal:
	.word	0x0000
	cmpl	___univ,$210
	bgeq	Lnbsd			# NetBSD
	cmpl	___univ,$201
	bgeq	Lobsd			# OpenBSD
	chmk	$signal			# classic signal(sig, handler) -> old handler in r0
	bcc	Lok
	jmp	cerror
Lobsd:					# OpenBSD sigaction(sig, &act, 0), act = {handler,0,0}
	clrl	-(sp)			# sa_flags
	clrl	-(sp)			# sa_mask
	movl	8(ap),-(sp)		# sa_handler
	movl	sp,r6
	pushl	$0			# oact = NULL
	pushl	r6			# &act
	pushl	4(ap)			# sig
	pushl	$3
	movl	sp,ap
	chmk	$sigaction
	bcc	Lsok
	jmp	cerror
Lnbsd:					# NetBSD __sigaction_sigtramp(sig,&nsa,0,0,0)
	clrl	-(sp)			# sa_flags   @20
	clrl	-(sp)			# sa_mask[3] @16
	clrl	-(sp)			# sa_mask[2] @12
	clrl	-(sp)			# sa_mask[1] @8
	clrl	-(sp)			# sa_mask[0] @4
	movl	8(ap),-(sp)		# sa_handler @0
	movl	sp,r6
	pushl	$0			# vers  = 0 (synthetic delivery)
	pushl	$0			# tramp = 0
	pushl	$0			# osa   = NULL
	pushl	r6			# &nsa
	pushl	4(ap)			# sig
	pushl	$5
	movl	sp,ap
	chmk	$nbsigaction
	bcc	Lsok
	jmp	cerror
Lsok:
	clrl	r0			# no oact fetched; return 0 (old handler unknown)
	ret
Lok:
	ret
