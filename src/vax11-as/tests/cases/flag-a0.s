/* Flag case -a0: cap .align at 2^0 */
/* .align (for -a), a local 'L' label (for -L), initialised data (for -R) and a */
/* pointer-sized unknown (for -d). */
	.globl	gsym
	.text
gsym:
	jbr	fwd
	.space	200
fwd:
	nop
	.align	3
	nop
L1:
	.long	L1
	.data
	.long	0x11223344
