/* Syntax errors.  as reports and keeps going, so one file exercises many paths; */
/* the golden pins both the message text and the recovery behaviour. */
	.text
	this_is_not_an_instruction
	movl	$1
	movl	$1,r0,r2,r3,r4,r5,r6,r7
	movl	%,r0
	movl	(r0
	.long	1 +
	.long	(1
	movl	r0,%99
	movl	$1,$2
	brb	r0
	nop
