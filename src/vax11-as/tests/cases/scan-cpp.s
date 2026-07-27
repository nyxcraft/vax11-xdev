/* The cpp line-marker form the C compiler emits ahead of each run of lines:
 * '#' at the start of a line, a line number, and an optional file name.  The
 * scanner consumes it and resets the reported position, so the error below is
 * attributed to "widget.c" line 500, not to this file. */
	.text
# 100 "widget.c"
	.long	0x11111111
# 499 "widget.c"
	.long	0x22222222
	bogus_instruction_here
# 1 "other.c"
	another_bogus_one
