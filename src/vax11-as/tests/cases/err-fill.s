/* .fill argument validation: the size must be 1..8 and every operand absolute. */
	.text
fwd:
	.fill	3,16,0
	.fill	3,0,0
	.fill	fwd,2,0
	.fill	2,fwd,0
	.fill	2,2,fwd
	.byte	0xff
