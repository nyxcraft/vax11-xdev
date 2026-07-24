/* Floating short-literal decode probe.
 *
 * A 6-bit short literal in a floating operand encodes exp<5:3>:frac<2:0> and
 * denotes the positive value (1 + frac/8) * 2^(exp - 1) -- so literal 0 is 0.5
 * and literal 0x0c (exp=1,frac=4) is 1.5.  Each VAX float type needs its own
 * bit layout for that value, and decode_opnd must build the right first
 * longword: F/D (8-bit exp, bias 128), G (11-bit exp, bias 1024), H (15-bit
 * exp, bias 16384).  A past bug mis-placed the D pattern (put it in the high
 * half), and G/H short literals were not handled at all (they fell through to
 * the integer literal), so this checks the exact decoded bits for every type.
 *
 * $0f/$0d assemble as short literals natively; this as has no $0g/$0h literal
 * syntax, so the G/H instructions are hand-encoded -- 0xFD (ESCD) escape,
 * opcode, then a short-literal operand byte -- and compared (cmpg/cmph)
 * against a reference bit pattern built in registers with movl.  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* F: literal 0 -> 0.5 -> 0x00004000 */
	movf	$0f0.5,r0
	cmpl	r0,$0x4000
	jneq	fail

	/* F: literal 0x0c -> 1.5 -> 0x000040c0 */
	movf	$0f1.5,r0
	cmpl	r0,$0x40c0
	jneq	fail

	/* D: literal 0 -> 0.5 -> low 0x00004000, high 0.  (The old decode's
	   dead else-branch would have made the low longword 0x40000000.) */
	movd	$0f0.5,r2
	cmpl	r2,$0x4000
	jneq	fail
	tstl	r3
	jneq	fail

	/* G: reference 0.5 = 0x00004000,0 in r4:r5; cmpg short-literal 0. */
	movl	$0x4000,r4
	clrl	r5
	.byte	0xfd,0x51,0x00,0x54	/* cmpg $0g0.5,r4 */
	jneq	fail

	/* G: reference 1.5 = 0x00004018,0 in r4:r5; cmpg short-literal 0x0c. */
	movl	$0x4018,r4
	clrl	r5
	.byte	0xfd,0x51,0x0c,0x54	/* cmpg $0g1.5,r4 */
	jneq	fail

	/* H: reference 0.5 = 0x00004000,0,0,0 in r6:r9; cmph short-literal 0. */
	movl	$0x4000,r6
	clrl	r7
	clrl	r8
	clrl	r9
	.byte	0xfd,0x71,0x00,0x56	/* cmph $0h0.5,r6 */
	jneq	fail

	/* H: reference 1.5 = 0x80004001,0,0,0 in r6:r9; cmph short-literal 0x0c. */
	movl	$0x80004001,r6
	clrl	r7
	clrl	r8
	clrl	r9
	.byte	0xfd,0x71,0x0c,0x56	/* cmph $0h1.5,r6 */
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
al:	.long	0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
