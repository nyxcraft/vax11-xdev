/* A source file with NO trailing newline.  fillinbuffer() scanned backward
 * for a line boundary with no lower bound and walked off the front of
 * inbuffer; the release build then silently dropped this last statement. */
	.text
	nop
	.long	0x11223344