/* Shift counts outside 0..63 are undefined in C; the host reduced them modulo
 * the word size, so the assembler computed a different constant than the VAX
 * these objects target.  Out-of-range counts now yield 0, with a warning. */
	.text
	.long	1<0
	.long	1<4
	.long	1<31
	.long	256>4
	.long	1<64
	.long	1<124
	.long	1>99
	.long	1<-4
