/* Mixed-width guest-memory consistency probe.
 *
 * The guest memory accessors (rb/r16/r32, wb/w16/w32) are byte-based and
 * little-endian; nothing type-puns.  This pins that contract: a value written
 * at one width must read back correctly at another, INCLUDING at an unaligned
 * address (the VAX permits unaligned operands).  If r32/w32 were ever
 * "optimized" into *(uint32_t *)p -- which would require -fno-strict-aliasing
 * and would fault or misread on the unaligned cases below -- this probe trips
 * instead of corrupting guest memory silently.  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* longword write, byte reads: little-endian order */
	movl	$0x11223344,buf
	movzbl	buf,r0
	cmpl	r0,$0x44
	jneq	fail
	movzbl	buf+1,r0
	cmpl	r0,$0x33
	jneq	fail
	movzbl	buf+2,r0
	cmpl	r0,$0x22
	jneq	fail
	movzbl	buf+3,r0
	cmpl	r0,$0x11
	jneq	fail

	/* byte writes, longword read: reassembles little-endian */
	movb	$0x78,buf
	movb	$0x56,buf+1
	movb	$0x34,buf+2
	movb	$0x12,buf+3
	cmpl	buf,$0x12345678
	jneq	fail

	/* UNALIGNED longword: write at buf+1, read back whole and by byte */
	movl	$0xdeadbeef,buf+1
	cmpl	buf+1,$0xdeadbeef
	jneq	fail
	movzbl	buf+1,r0
	cmpl	r0,$0xef
	jneq	fail
	movzbl	buf+4,r0
	cmpl	r0,$0xde
	jneq	fail

	/* UNALIGNED word: write/read at buf+3 */
	movw	$0xabcd,buf+3
	movzwl	buf+3,r0
	cmpl	r0,$0xabcd
	jneq	fail

	/* write(1,"ok\n",3), exit(0) */
	movl	$3,al
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	$1,r0
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	.data
buf:	.long	0,0,0
al:	.long	0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
