/* .org sets the location counter forward; the gap is zero-filled. */
	.text
	.byte	0x11
	.org	8
	.byte	0x22
	.org	16
	.long	0x33445566
