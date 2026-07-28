/* 4.4BSD directory format and quad file offsets (VAX11_UNIVERSE=4.4).
 *
 * Two pieces of marshalling that 4.4 changed and that fail SILENTLY rather
 * than loudly if apsim gets them wrong -- which is why they get their own
 * test rather than an eyeball over the code:
 *
 *   struct dirent.  4.2 spends bytes 6 and 7 on a u_short d_namlen; 4.4 split
 *   them into d_type then d_namlen.  Write the 4.2 form to a 4.4 reader on a
 *   little-endian VAX and every name comes back with d_namlen == 0 -- an empty
 *   directory, reported successfully.  The check below reads byte 7 and
 *   insists it matches where the NUL actually is.
 *
 *   off_t became a quad, so lseek/truncate/ftruncate moved to 199/200/201 and
 *   take the offset as two longwords, low first.  A handler that read only the
 *   low word would pass every test whose files are under 4 GB, so the check
 *   here seeks with a HIGH word set and requires it to come back.
 *
 * getdirentries(196) is 4.4's own number; apsim serves it from the directory
 * snapshot it already builds at open time, which is the same contract.
 */
	.text
	.globl	_main
_main:
	.word	0

	/* ---- open("/", O_RDONLY) and read it with getdirentries(196) -- */
	pushl	$0
	pushl	$slash
	pushl	$2
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd

	pushl	$basep
	pushl	$512
	pushl	$dbuf
	pushl	fd
	pushl	$4
	movl	sp,ap
	chmk	$196
	jcs	fail
	tstl	r0
	jeql	fail			/* "/" is never empty */

	/* First entry: d_fileno 0, d_reclen 4, d_type 6, d_namlen 7, name 8.
	 * Walk to the first entry with a nonzero inode -- the snapshot never
	 * emits free slots, so that is simply the first record.
	 */
	movzwl	dbuf+4,r1		/* d_reclen */
	cmpl	r1,$8
	jlss	fail			/* a record must hold its own header */

	movzbl	dbuf+7,r2		/* d_namlen -- 0 under the 4.2 layout */
	tstl	r2
	jeql	fail

	/* the name must be NUL-terminated exactly at d_namlen */
	movab	dbuf+8,r3
	movb	(r3)[r2],r4
	tstb	r4
	jneq	fail			/* name[namlen] must be the NUL */
	subl3	$1,r2,r5
	movb	(r3)[r5],r4
	tstb	r4
	jeql	fail			/* ...and the byte before it must not be */

	/* d_reclen must at least cover the header, the name and its NUL */
	addl3	$9,r2,r0
	cmpl	r1,r0
	jlss	fail

	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6			/* close */

	/* ---- a quad offset that does not fit in one longword ---------- */
	pushl	$0600
	pushl	$0x601			/* O_RDWR|O_CREAT|O_TRUNC */
	pushl	$tmpf
	pushl	$3
	movl	sp,ap
	chmk	$5
	jcs	fail
	movl	r0,fd

	/* lseek(fd, pad, offset_lo, offset_hi, SEEK_SET) with hi = 1, i.e.
	 * 4 GiB + 5.  A handler that ignores the high longword lands at 5.
	 */
	pushl	$0			/* SEEK_SET */
	pushl	$1			/* offset high */
	pushl	$5			/* offset low  */
	pushl	$0			/* pad         */
	pushl	fd
	pushl	$5
	movl	sp,ap
	chmk	$199
	jcs	fail
	cmpl	r0,$5
	jneq	fail			/* low half */
	cmpl	r1,$1
	jneq	fail			/* high half -- the actual point */

	/* ftruncate(fd, length_lo, length_hi) back to nothing, then confirm
	 * with lseek(SEEK_END) that the file really is empty again.
	 */
	pushl	$0
	pushl	$0
	pushl	fd
	pushl	$3
	movl	sp,ap
	chmk	$201
	jcs	fail

	pushl	$2			/* SEEK_END */
	pushl	$0
	pushl	$0
	pushl	$0
	pushl	fd
	pushl	$5
	movl	sp,ap
	chmk	$199
	jcs	fail
	tstl	r0
	jneq	fail
	tstl	r1
	jneq	fail

	pushl	fd
	pushl	$1
	movl	sp,ap
	chmk	$6
	pushl	$tmpf
	pushl	$1
	movl	sp,ap
	chmk	$10			/* unlink */

	pushl	$3
	pushl	$okmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1

fail:
	pushl	$5
	pushl	$badmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$1
	pushl	$1
	movl	sp,ap
	chmk	$1

	.data
slash:	.asciz	"/"
tmpf:	.asciz	"apsim-b44-quad.tmp"
okmsg:	.asciz	"ok\n"
badmsg:	.asciz	"bad\n"
	.align	2
fd:	.long	0
basep:	.long	0
dbuf:	.space	512
