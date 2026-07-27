/* .ABORT stops the assembly where it stands. */
	.text
	.long	0x11223344
	.ABORT
	.long	0x55667788
