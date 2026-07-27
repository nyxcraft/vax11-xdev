/* Operand-class validation in ascode.c: each instruction below violates the
 * access class its table entry declares -- writing a literal, taking the
 * address of a register, indexing a register or a literal, and using the PC as
 * an index register. */
	.text
lbl:
	movl	r0,$5			/* modifying a constant */
	movab	r0,r1			/* addressing a register */
	movab	$5,r1			/* addressing an immediate */
	movl	r0[r1],r2		/* indexing the register file */
	movl	$5[r1],r2		/* indexing a constant */
	movl	lbl[pc],r0		/* PC used as index */
	movl	r0,r1,r2		/* too many arguments */
	movl	r0			/* too few arguments */
	nop
