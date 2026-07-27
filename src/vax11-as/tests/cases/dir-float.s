/* F and D floating literals, in both .float/.double storage and as immediate */
/* operands.  The $0f/$0d values chosen include ones that fit the 6-bit short */
/* literal encoding and ones that do not. */
	.text
	.float	0f1.0
	.float	0f-1.0
	.float	0f0.5
	.float	0f3.14159
	.float	0f0.0
	.double	0d1.0
	.double	0d-2.5
	.double	0d1.0e10
	movf	$0f1.0,r0
	movf	$0f0.5,r1
	movf	$0f3.14159,r2
	movd	$0d1.0,r4
	movd	$0d7.5,r6
