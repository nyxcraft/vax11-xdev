/* An unterminated string whose last content is a backslash escape, at end of
 * file.  The collection loop tested each character for membership in the
 * string-escape class; the EOFCHAR/NEEDCHAR buffer sentinels are negative and
 * belong to no class, so the loop read on past the end of the input buffer.
 * Two bytes were enough. */
	.text
	.ascii	"trailing escape \\