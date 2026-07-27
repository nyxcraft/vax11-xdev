/* Numeric local labels: Nf refers forward, Nb backward, and the same number is */
/* reusable.  Forward references are what drive the two-pass fixups. */
	.text
1:	.long	1b
	brb	1f
	.long	2f
1:	.long	1b
2:	.long	1b
	brb	2f
2:	.long	2b
	.long	1b
9:	.long	9b
	.long	9b
