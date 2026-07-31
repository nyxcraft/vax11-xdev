# C library -- signal.  signal(3) is a wrapper, and WHICH kernel call it wraps
# moved across the eras, so dispatch on the __univ id the linker stamped:
#   __univ >= 210  NetBSD: __sigaction_sigtramp(340) with a 24-byte struct
#                  sigaction{handler@0, sigset_t mask@4 (16B), flags@20}; pass
#                  tramp=0/vers=0 so apsim uses its synthetic delivery path.
#   __univ 201-202 OpenBSD: sigaction(46) with a 12-byte {handler,mask,flags}.
#   __univ >= 42   4.2BSD onward -- INCLUDING Net/2 and 4.4 -- wrap sigvec(108),
#                  which is what real 4.x signal() did: reliable signals, not the
#                  V7 one-shot.  This is not just fidelity.  Net/2 renumbered
#                  signal(48) into sigprocmask, so the old V7 trap returns EINVAL
#                  on Net/2/Reno/4.4 -- but every 4.x release KEPT sigvec(108).
#                  Wrapping sigvec is thus the call that both is faithful and
#                  works across the whole lineage; and it needs no way to tell
#                  Reno (id 43) from plain 4.3 (43), because both want sigvec.
#   __univ <  42   V7/32V/3BSD/4.0/4.1: the classic signal(2) trap (48); sigvec
#                  did not exist before 4.2.
# signal() returns the old handler; the wrapper paths do not fetch it, so 0.

	.set	signal,48
	.set	sigvec,108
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
	cmpl	___univ,$42
	bgeq	Lsigvec			# 4.2BSD onward (incl. Net/2, Reno, 4.4)
	chmk	$signal			# V7..4.1: classic signal(sig,handler) -> old in r0
	bcc	Lok
	jmp	cerror
Lsigvec:				# sigvec(sig, &vec, 0); vec = {handler, mask 0, flags 0}
	clrl	-(sp)			# sv_flags
	clrl	-(sp)			# sv_mask
	movl	8(ap),-(sp)		# sv_handler
	movl	sp,r6
	pushl	$0			# ovec = NULL (old handler not fetched)
	pushl	r6			# &vec
	pushl	4(ap)			# sig
	pushl	$3
	movl	sp,ap
	chmk	$sigvec
	bcc	Lsok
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
