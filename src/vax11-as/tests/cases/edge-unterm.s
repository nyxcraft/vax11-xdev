/* An unterminated string literal running into end of file.  fillinbuffer()
 * returns 0 there, which was assigned to inbufptr and then dereferenced by
 * ungetc as *--inbufptr -- a null pointer write. */
	.text
	.ascii	"never closed
