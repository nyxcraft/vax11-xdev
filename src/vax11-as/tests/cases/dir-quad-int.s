/* .quad is a D_float under 4.0/4.1 and an 8-byte integer from 4.1c on; this */
/* case pins the 4.1c+ integer reading (feat_quad_integer). */
	.text
	.quad	1
	.quad	-1
	.quad	0x1122334455667788
	.octa	1
