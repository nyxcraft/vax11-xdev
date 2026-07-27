/* Numbered text/data segments.  as keeps a location counter per segment and */
/* concatenates them in order at the end, so the final layout differs from the */
/* source order. */
	.text 0
	.long	0x00000000
	.data 0
	.long	0xd0d0d0d0
	.text 1
	.long	0x11111111
	.data 1
	.long	0xd1d1d1d1
	.text 0
	.long	0x000000ff
	.text 2
	.long	0x22222222
	.data 3
	.long	0xd3d3d3d3
	.text 3
	.long	0x33333333
