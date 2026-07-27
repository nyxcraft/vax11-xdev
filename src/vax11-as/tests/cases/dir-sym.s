/* Symbol-defining directives and the symbol table they produce. */
	.globl	exported
	.comm	commonblk,16
	.comm	commonbig,1024
	.lcomm	localbss,32
	.lcomm	localbss2,8
	.set	absval,0x1234
	.set	derived,absval+4
	.lsym	lsymval,99
	.text
exported:
	.long	absval
	.long	derived
	.long	commonblk
	.long	localbss
	.globl	fwddecl
	.long	fwddecl
notexported:
	.long	notexported
