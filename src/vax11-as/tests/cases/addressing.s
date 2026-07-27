/* One instruction per VAX operand specifier, so a change to operand encoding */
/* shows up as a byte diff against a known-good table rather than silently. */
	.text
base:
	movl	$0,r0	/* short literal (0..63) */
	movl	$63,r0
	movl	$64,r0	/* too big for a literal -> immediate */
	movl	$-1,r0
	movl	r1,r2	/* register */
	movl	(r1),r2	/* register deferred */
	movl	-(r1),r2	/* autodecrement */
	movl	(r1)+,r2	/* autoincrement */
	movl	*(r1)+,r2	/* autoincrement deferred (absolute) */
	movl	4(r1),r2	/* byte displacement */
	movl	1000(r1),r2	/* word displacement */
	movl	100000(r1),r2	/* long displacement */
	movl	*4(r1),r2	/* byte displacement deferred */
	movl	B^4(r1),r2	/* forced byte displacement */
	movl	W^4(r1),r2	/* forced word displacement */
	movl	L^4(r1),r2	/* forced long displacement */
	movl	base[r3],r0	/* indexed */
	movl	4(r1)[r3],r0	/* displacement + index */
	movl	*$0x100,r0	/* absolute */
	movl	base,r0	/* pc-relative */
	movl	*base,r0	/* pc-relative deferred */
	movab	base,r0
	pushal	base
	clrl	r0
	movq	r0,r2
	movb	$1,r0
	movw	$1,r0
	addl3	r0,r1,r2
	tstl	r0
	nop
	ret
