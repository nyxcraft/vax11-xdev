/* Data-emitting directives: sizes, endianness and the loc-counter arithmetic. */
/* .quad here is the 4.0/4.1 reading (a D_float), which --std=bsd41c+ changes to */
/* an 8-byte integer -- see dir-quad-int.s for the other side of that gate. */
	.text
	.byte	0,1,127,-1,-128,0xff
	.word	0,1,-1,0x1234,32767,-32768
	.long	0,1,-1,0x12345678
	.int	0x0a0b0c0d
	.space	5
	.fill	3,2,0xabcd
	.fill	2,4,0x11223344
	.align	2
	.byte	0xee
	.align	3
	.byte	0xff
	.data
	.long	0x99887766
	.byte	1,2,3
