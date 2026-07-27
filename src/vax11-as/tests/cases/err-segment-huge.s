/* Segment sizes go into 32-bit a.out header fields and the VAX has a 32-bit
 * address space, so anything at or past 4 GiB cannot be represented.  The
 * host accumulates in a 64-bit long, and assigning that straight into
 * hdr.a_text truncated silently: this source used to produce an object whose
 * header claimed 4 bytes of text while the file held 4 GiB, exit status 0. */
	.text
	.space	0x40000000
	.space	0x40000000
	.space	0x40000000
	.space	0x40000000
	.byte	0xaa
