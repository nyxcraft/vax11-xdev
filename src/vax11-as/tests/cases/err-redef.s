/* Redefinition and phase errors: the same label defined twice, and a .set that */
/* moves between the passes. */
	.text
dup:
	.long	1
dup:
	.long	2
	.globl	dup
	.set	dup,7
