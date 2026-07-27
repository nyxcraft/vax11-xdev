/* Debugger directives.  .stabs carries a name, .stabn none, .stabd takes its */
/* value from the current location counter; all three land in the symbol table */
/* with the raw stab type preserved. */
	.text
	.stabs	"source.c",0x64,0,0,0
	.long	0x11111111
	.stabn	0x44,0,7,0
	.long	0x22222222
	.stabd	0x44,0,9
	.long	0x33333333
	.stabs	"localvar",0x80,0,1,4
	.stabs	"func:F1",0x24,0,0,0
