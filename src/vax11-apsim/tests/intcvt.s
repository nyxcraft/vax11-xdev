/* Integer MOVE / CONVERT / COMPARE / TEST probe.
 *
 * Self-checking exercise of the base-ISA integer data-movement instructions:
 * plain moves (movb/movw/movl) and their partial-width writes, the zero- and
 * sign-extending forms (movz*, cvt widen), the truncating converts (cvt narrow,
 * with V on overflow), the full family of signed vs UNSIGNED compare orderings
 * (the case where a is signed-less but unsigned-greater than b), tst/clr, the
 * one's-complement move (mcom), bit-test (bit), quadword move (movq), address
 * move (movab/moval), and pushl.  Every expected value is derived from VAX
 * semantics (two's complement, sign vs zero extension, and the CMP rule that
 * sets N from the signed and C from the UNSIGNED comparison), not copied from
 * apsim's output.  r11 holds the id of the running test; on failure it becomes
 * the exit code.  Prints exactly "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- test 1: movb writes only the low byte, leaves the upper 3 --- */
	movl	$1,r11
	movl	$0x11223344,r0
	movb	$0x99,r0
	cmpl	r0,$0x11223399
	jneq	fail

	/* --- test 2: movw writes only the low word --- */
	movl	$2,r11
	movl	$0x11223344,r0
	movw	$0x8899,r0
	cmpl	r0,$0x11228899
	jneq	fail

	/* --- test 3: movl whole longword; sets N from sign, Z from zero --- */
	movl	$3,r11
	movl	$0xdeadbeef,r0
	cmpl	r0,$0xdeadbeef
	jneq	fail
	movl	$0xffffffff,r0		/* negative: N=1, V=0 -> not >=0 */
	jgeq	fail
	movl	$0,r0			/* zero: Z=1 -> not != 0 */
	jneq	fail

	/* --- test 4: movl leaves C unchanged (VAX MOV never touches C) --- */
	movl	$4,r11
	cmpl	$3,$5			/* 3<5 unsigned -> C=1 */
	movl	$0,r0			/* MOV must preserve C */
	jcc	fail			/* C must still be 1 */

	/* --- test 5: movzbl 0x80 zero-extends to 0x00000080 (N=0) --- */
	movl	$5,r11
	movl	$0xaaaaaaaa,r0
	movzbl	$0x80,r0
	jlss	fail			/* result positive: N=0 */
	cmpl	r0,$0x00000080
	jneq	fail

	/* --- test 6: cvtbl 0x80 sign-extends to 0xffffff80 (N=1, V=0) --- */
	movl	$6,r11
	cvtbl	$0x80,r0
	jgeq	fail			/* negative: N=1 */
	jvs	fail			/* widen never overflows: V=0 */
	cmpl	r0,$0xffffff80
	jneq	fail

	/* --- test 7: movzwl 0x8000 -> 0x00008000 --- */
	movl	$7,r11
	movl	$0xaaaaaaaa,r0
	movzwl	$0x8000,r0
	jlss	fail			/* positive */
	cmpl	r0,$0x00008000
	jneq	fail

	/* --- test 8: cvtwl 0x8000 sign-extends to 0xffff8000 --- */
	movl	$8,r11
	cvtwl	$0x8000,r0
	jgeq	fail			/* negative */
	jvs	fail			/* widen: V=0 */
	cmpl	r0,$0xffff8000
	jneq	fail

	/* --- test 9: movzbw 0x80 -> low word 0x0080, upper word kept --- */
	movl	$9,r11
	movl	$0xaaaaaaaa,r0
	movzbw	$0x80,r0
	cmpl	r0,$0xaaaa0080
	jneq	fail

	/* --- test 10: cvtbw 0x80 sign-extends low word to 0xff80 --- */
	movl	$10,r11
	movl	$0xaaaaaaaa,r0
	cvtbw	$0x80,r0
	cmpl	r0,$0xaaaaff80
	jneq	fail

	/* --- test 11: cvtlb truncates; V set when value won't fit a byte --- */
	movl	$11,r11
	movl	$0xaaaaaaaa,r0
	cvtlb	$0x12345678,r0		/* keep low byte 0x78 only */
	jvc	fail			/* 0x12345678 overflows a byte: V=1 */
	cmpl	r0,$0xaaaaaa78
	jneq	fail

	/* --- test 12: cvtlb of a value that DOES fit a signed byte: V=0 --- */
	movl	$12,r11
	movl	$0xaaaaaaaa,r0
	cvtlb	$0xffffff97,r0		/* -105 fits a signed byte */
	jvs	fail			/* no overflow: V=0 */
	cmpl	r0,$0xaaaaaa97
	jneq	fail

	/* --- test 13: cvtlw truncates long->word, V on overflow --- */
	movl	$13,r11
	movl	$0xaaaaaaaa,r0
	cvtlw	$0x00012345,r0
	jvc	fail			/* 0x12345 won't fit a word: V=1 */
	cmpl	r0,$0xaaaa2345
	jneq	fail

	/* --- test 14: cvtwb truncates word->byte, V on overflow --- */
	movl	$14,r11
	movl	$0xaaaaaaaa,r0
	cvtwb	$0x1234,r0
	jvc	fail			/* 0x1234 won't fit a byte: V=1 */
	cmpl	r0,$0xaaaaaa34
	jneq	fail

	/* --- test 15: cvtwb of value that fits a signed byte: V=0 --- */
	movl	$15,r11
	movl	$0xaaaaaaaa,r0
	cvtwb	$0xffef,r0		/* -17 fits a signed byte */
	jvs	fail			/* no overflow: V=0 */
	cmpl	r0,$0xaaaaaaef
	jneq	fail

	/* --- test 16: cmpl a>b (5,3): greater signed AND unsigned, != --- */
	movl	$16,r11
	cmpl	$5,$3
	jeql	fail			/* not equal */
	jlss	fail			/* not signed-less */
	jleq	fail			/* not signed <= */
	jlequ	fail			/* not unsigned <= */
	jcs	fail			/* C=0: not unsigned-less */

	/* --- test 17: cmpl a<b (3,5): less signed AND unsigned --- */
	movl	$17,r11
	cmpl	$3,$5
	jeql	fail
	jgtr	fail			/* not signed-greater */
	jgeq	fail			/* N=1: signed-less confirmed */
	jgtru	fail			/* not unsigned-greater */
	jcc	fail			/* C=1: unsigned-less confirmed */

	/* --- test 18: cmpl signed/unsigned DIVERGENCE (0xffffffff, 1) --- */
	/* -1 <  1 signed (N=1) but 4294967295 > 1 unsigned (C=0)         */
	movl	$18,r11
	cmpl	$0xffffffff,$1
	jeql	fail
	jgeq	fail			/* signed-less: N=1 */
	jgtr	fail			/* not signed-greater */
	jlequ	fail			/* unsigned-greater: not <= */
	jcs	fail			/* C=0: not unsigned-less */

	/* --- test 19: cmpl equality (0x1000,0x1000) --- */
	movl	$19,r11
	cmpl	$0x1000,$0x1000
	jneq	fail			/* equal: Z=1 */
	jlss	fail
	jgtr	fail
	jcs	fail			/* C=0 on equal */
	jlssu	fail			/* not unsigned-less */

	/* --- test 20: cmpw ignores upper bytes; divergence at word width --- */
	movl	$20,r11
	movl	$0xffff8000,r0		/* word 0x8000 = -32768 signed */
	movl	$0x77770001,r1		/* word 0x0001 = 1 */
	cmpw	r0,r1
	jeql	fail
	jgeq	fail			/* signed-less: N=1 */
	jlequ	fail			/* unsigned-greater */
	jcs	fail			/* C=0 */

	/* --- test 21: cmpb ignores upper bytes; divergence at byte width --- */
	movl	$21,r11
	movl	$0x11223380,r0		/* byte 0x80 = -128 signed, 128 unsigned */
	movl	$0x44556601,r1		/* byte 0x01 */
	cmpb	r0,r1
	jeql	fail
	jgeq	fail			/* signed-less */
	jlequ	fail			/* unsigned-greater */

	/* --- test 22: tstl of 0 -> Z=1, N=0 --- */
	movl	$22,r11
	tstl	$0
	jneq	fail			/* Z=1 */
	jlss	fail			/* N=0 */

	/* --- test 23: tstl of negative -> N=1; and tst CLEARS C --- */
	movl	$23,r11
	cmpl	$3,$5			/* set C=1 first */
	tstl	$0xffffffff		/* tst must clear C, set N=1 */
	jgeq	fail			/* N=1 */
	jcs	fail			/* C cleared to 0 */

	/* --- test 24: tstw looks at the low word only --- */
	movl	$24,r11
	movl	$0x12348000,r0		/* word 0x8000 is negative */
	tstw	r0
	jgeq	fail			/* N=1 */

	/* --- test 25: tstb looks at the low byte only --- */
	movl	$25,r11
	movl	$0xffffff00,r0		/* low byte 0 despite high bytes set */
	tstb	r0
	jneq	fail			/* Z=1 */

	/* --- test 26: clrl zeroes and sets Z=1 --- */
	movl	$26,r11
	movl	$0x7fffffff,r0
	clrl	r0
	jneq	fail			/* Z=1 immediately after clr */
	tstl	r0
	jneq	fail			/* value really is 0 */

	/* --- test 27: clrb clears only the low byte --- */
	movl	$27,r11
	movl	$0xffffffff,r0
	clrb	r0
	cmpl	r0,$0xffffff00
	jneq	fail

	/* --- test 28: clrw clears only the low word --- */
	movl	$28,r11
	movl	$0xffffffff,r0
	clrw	r0
	cmpl	r0,$0xffff0000
	jneq	fail

	/* --- test 29: clrq zeroes 8 bytes and sets Z=1 --- */
	movl	$29,r11
	clrq	clrbuf
	jneq	fail			/* Z=1 */
	tstl	clrbuf
	jneq	fail
	tstl	clrbuf+4
	jneq	fail

	/* --- test 30: mcomb one's-complements the low byte only, sets N --- */
	movl	$30,r11
	movl	$0xaaaaaaaa,r0
	mcomb	$0x0f,r0		/* ~0x0f = 0xf0 in the low byte */
	jgeq	fail			/* byte 0xf0 negative: N=1 */
	cmpl	r0,$0xaaaaaaf0
	jneq	fail

	/* --- test 31: bitb AND-test sets N (byte high bit) and Z --- */
	movl	$31,r11
	bitb	$0x80,$0x80		/* 0x80 & 0x80 = 0x80 -> N=1, Z=0 */
	jeql	fail			/* Z=0 */
	jgeq	fail			/* N=1 */
	bitb	$0x01,$0x80		/* 0x80 & 0x01 = 0 -> Z=1 */
	jneq	fail

	/* --- test 32: bitw AND-test at word width --- */
	movl	$32,r11
	bitw	$0x8000,$0xffff		/* -> 0x8000 -> N=1, Z=0 */
	jeql	fail
	jgeq	fail
	bitw	$0x0100,$0x00ff		/* -> 0 -> Z=1 */
	jneq	fail

	/* --- test 33: movab and moval yield the same address; it is usable --- */
	movl	$33,r11
	movab	tstval,r0
	moval	tstval,r1
	cmpl	r0,r1			/* both compute &tstval */
	jneq	fail
	movl	(r0),r2			/* deref must reach the datum */
	cmpl	r2,$0x0badf00d
	jneq	fail

	/* --- test 34: movq loads a quadword into a register pair, sets N --- */
	movl	$34,r11
	movq	qsrc,r0			/* r0=low 0x0badf00d, r1=high 0xfeedface */
	jgeq	fail			/* high longword negative: N=1 */
	cmpl	r0,$0x0badf00d
	jneq	fail
	cmpl	r1,$0xfeedface
	jneq	fail

	/* --- test 35: movq of a zero quadword sets Z=1; both halves moved --- */
	movl	$35,r11
	movq	qzero,r2
	jneq	fail			/* Z=1 */
	tstl	r2
	jneq	fail
	tstl	r3
	jneq	fail

	/* --- test 36: movq stores a full quadword to memory --- */
	movl	$36,r11
	movq	qsrc,r0
	movq	r0,qbuf
	cmpl	qbuf,$0x0badf00d
	jneq	fail
	cmpl	qbuf+4,$0xfeedface
	jneq	fail

	/* --- test 37: pushl decrements sp by 4 and stores the longword --- */
	movl	$37,r11
	movl	sp,r6			/* save sp */
	pushl	$0x0badf00d
	cmpl	(sp),$0x0badf00d	/* value landed at top of stack */
	jneq	fail
	movl	r6,r5
	subl2	$4,r5			/* sp should equal old sp - 4 */
	cmpl	r5,sp
	jneq	fail
	movl	r6,sp			/* restore sp */

	/* write(1,"ok\n",3), exit(0) */
	movl	$3,al
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	r11,r0
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
tstval:	.long	0x0badf00d
qsrc:	.long	0x0badf00d,0xfeedface
qzero:	.long	0,0
qbuf:	.long	0x11111111,0x22222222
clrbuf:	.long	0x33333333,0x44444444
