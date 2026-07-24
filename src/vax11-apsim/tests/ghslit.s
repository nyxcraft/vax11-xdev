/* G/H float short-literal ASSEMBLY probe.
 *
 * Companion to fltlit.s: that one hand-encodes the G/H instructions to test
 * apsim's decode in isolation; this one uses vax11-as's native $0g/$0h
 * short-literal syntax, so it exercises the whole as -> apsim path.  If as
 * mis-encodes the short literal (or apsim mis-decodes it), the compares below
 * fail.  The decoded bit patterns are: 0.5 -> first longword 0x00004000, and
 * G 1.0 -> 0x00004010 (0.5+0.5 via addg3).  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* movg $0g0.5 -> r0:r1 = 0x00004000, 0 */
	movg	$0g0.5,r0
	cmpl	r0,$0x4000
	jneq	fail
	tstl	r1
	jneq	fail

	/* addg3 $0g0.5,$0g0.5 = 1.0 -> r2:r3 = 0x00004010, 0 */
	addg3	$0g0.5,$0g0.5,r2
	cmpl	r2,$0x4010
	jneq	fail
	tstl	r3
	jneq	fail

	/* movh $0h0.5 -> r4:r7 = 0x00004000, 0, 0, 0 */
	movh	$0h0.5,r4
	cmpl	r4,$0x4000
	jneq	fail
	tstl	r5
	jneq	fail
	tstl	r6
	jneq	fail
	tstl	r7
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
