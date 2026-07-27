/* Expression evaluation: every operator, precedence, and the relocation type */
/* that each combination yields. */
	.set	a,12
	.set	b,5
	.text
	.long	a+b
	.long	a-b
	.long	a*b
	.long	a/b
	.long	a%b
	.long	a&b
	.long	a|b
	.long	a^b
	.long	a!b			/* ornot */
	.long	a<<2
	.long	a>>2
	.long	~a
	.long	-a
	.long	a+b*2	/* no precedence: strictly left to right */
	.long	(a+b)*2
	.long	a-b+2
lbl:
	.long	lbl	/* text-relative */
	.long	lbl+8
	.long	lbl-4
	.long	extsym	/* external */
	.long	extsym+16
	.globl	extsym
	.data
dlbl:
	.long	dlbl	/* data-relative */
