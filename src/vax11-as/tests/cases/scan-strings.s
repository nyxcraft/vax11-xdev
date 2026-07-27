/* String escape decoding in the scanner: octal escapes, the named escapes, and
 * a literal newline inside a string constant (which as accepts with a
 * warning). */
	.text
	.ascii	"\0\1\7\10\77\177\377"
	.ascii	"\b\n\r\t\f"
	.ascii	"\\\"'"
	.asciz	"octal:\101\102\103"
	.ascii	"line one
line two"
	.byte	0xee
