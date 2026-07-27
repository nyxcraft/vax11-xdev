/* Bit-field syntax <value>:<width>: fields must stay inside a longword and the */
/* value must not need relocation. */
	.text
	.long	1:8
	.long	1:8,2:8,3:8,4:8
	.long	1:33
lbl:
	.long	lbl:8
	.byte	0xff
