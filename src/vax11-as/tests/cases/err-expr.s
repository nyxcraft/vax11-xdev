/* Expression and relocation errors. */
	.set	a,1
	.text
	.long	1/0
	.long	1%0
lbl:
	.data
dlbl:
	.long	lbl*dlbl
	.long	lbl+dlbl
	.long	undefined_forever
	.text
	.align	99
	.byte	1
/* A parenthesised subexpression is only accepted at the START of an
 * expression (the droppedLP hack); after an operator, `(' is read as the
 * start of a register displacement instead, so this is a syntax error. */
	.long	1-(2-3)
