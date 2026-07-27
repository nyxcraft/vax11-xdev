/* Assembled under every --std era preset.  The presets move byte-visible things: */
/* the a.out magic, the data-segment rounding, the symbol-table format (inline */
/* name vs string table), the float conversion engine, and whether .quad is an */
/* integer.  One source, nine goldens, so an era regression is obvious. */
	.globl	entry
	.text
entry:
	movl	$1,r0
	.float	0f1.0
	.float	0f0.1
	.double	0d1.0
	.double	0d0.1
	movf	$0f1.0,r0
	movf	$0f0.1,r1
	.data
	.long	0x11223344
	.byte	1
	.comm	cblk,8
	.lcomm	lblk,4
