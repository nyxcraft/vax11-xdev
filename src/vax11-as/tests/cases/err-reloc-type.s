/* combine() indexes 6x6 relocation matrices with (e_xtype & XTYPE) >> 1, which
 * spans 0..15.  A symbol carrying a type outside the six the tables describe --
 * a stab entry keeps its own bits in s_type -- indexed them out of bounds. */
	.text
lbl:
	.stabs	"dbg",0x64,0,0,0
	.long	lbl+1
	.long	lbl-lbl
	.data
dlbl:
	.long	dlbl+lbl
	.long	dlbl*2
