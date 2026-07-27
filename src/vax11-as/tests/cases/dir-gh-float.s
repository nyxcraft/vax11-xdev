/* G and H floating: the 0xFD-escape instruction set plus the 4.1c+ directives. */
	.text
	.gfloat	0g1.0
	.gfloat	0g-2.5
	.hfloat	0h1.0
	.hfloat	0h-2.5
	.ffloat	0f1.5
	.dfloat	0d1.5
	.octa	0x0102030405060708
	movg	$0g1.0,r0
	movh	$0h1.0,r2
