/* A trailing comma leaves the parser holding a token that is not an
 * expression.  The expr() macro's fast path cast that token code straight to
 * a struct exp * and every caller then dereferenced it -- eight bytes of
 * source were enough to segfault the assembler. */
	.text
	.byte	0,
	.word	1,
	.long	2,
	.long	,
	.byte	0xaa
