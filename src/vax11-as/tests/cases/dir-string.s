/* .ascii / .asciz, including escapes and a string long enough that the scanner */
/* splits it across STRING tokens (the MAXSTRLG=127 boundary). */
	.text
	.ascii	"hello"
	.asciz	"world"
	.ascii	"tab\there\n"
	.ascii	"quote\"backslash\\"
	.asciz	""
	.ascii	"0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
	.byte	0xaa
