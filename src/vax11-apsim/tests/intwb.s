/* Word- and byte-width integer ALU: results, condition codes, partial writes.
 *
 * These instructions are implemented but no probe had ever executed them
 * (tests/opcov.sh listed addw3, subw2, subw3, mulw3, divw2, divw3, the bisw,
 * bicw and xorw pairs, xorb3, incb, decb, mnegw, popr and pushr among the
 * code uses them constantly.  The longword forms of the same operations turned
 * out to carry a batch of condition-code bugs, and a wrong V or C is invisible
 * until something branches on it -- which is why running real binaries does not
 * establish it.
 *
 * Every expectation below is derived from the VAX architecture, not from what
 * apsim prints:
 *   ADD  N/Z from the result, V on signed overflow, C on the unsigned carry out
 *   SUB  N/Z, V on signed overflow, C on the unsigned BORROW
 *   MUL  N/Z, V if the product does not fit, C <- 0
 *   DIV  N/Z, V on overflow (including min/-1), C <- 0
 *   BIS/BIC/XOR  N/Z, V <- 0, C UNCHANGED
 *   INC/DEC  as ADD/SUB of 1
 *   MNEG N/Z, V if the source was the maximum negative, C <- result NEQ 0
 * and a word/byte destination must leave the rest of the register alone.
 *
 * r11 holds the running test id; on failure it becomes the exit code.  Prints
 * exactly "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 1: addw3 signed overflow: 0x7fff + 1 -> 0x8000, N=1 V=1 C=0 --- */
	movl	$1,r11
	movl	$0xaaaa7fff,r0
	addw3	$1,r0,r1
	jgeq	fail			/* N set */
	jvc	fail			/* V set: signed overflow */
	jcs	fail			/* C clear: no unsigned carry out */
	cmpw	r1,$0x8000
	jneq	fail

	/* --- 2: addw3 unsigned carry: 0xffff + 1 -> 0, Z=1 C=1 V=0 --- */
	movl	$2,r11
	movl	$0x1234ffff,r0
	addw3	$1,r0,r1
	jneq	fail			/* Z set */
	jcc	fail			/* C set: carry out of the word */
	jvs	fail			/* V clear: -1 + 1 does not overflow */

	/* --- 3: a word destination leaves the upper half alone --- */
	movl	$3,r11
	movl	$0x5555aaaa,r1
	addw3	$1,$0,r1		/* writes only the low word */
	cmpl	r1,$0x55550001
	jneq	fail

	/* --- 4: subw2 signed overflow: 0x8000 - 1 -> 0x7fff, V=1 C=0 --- */
	movl	$4,r11
	movl	$0x11118000,r2
	subw2	$1,r2			/* r2 = r2 - 1 */
	jvc	fail			/* V set */
	jlss	fail			/* N clear: 0x7fff is positive */
	jcs	fail			/* C clear: no borrow */
	cmpw	r2,$0x7fff
	jneq	fail

	/* --- 5: subw3 borrow: 0 - 1 -> 0xffff, N=1 C=1 V=0 --- */
	movl	$5,r11
	clrl	r3
	subw3	$1,r3,r4		/* r4 = r3 - 1 */
	jgeq	fail			/* N set */
	jcc	fail			/* C set: unsigned borrow */
	jvs	fail			/* V clear */

	/* --- 6: mulw3 overflow: 0x100 * 0x100 = 0x10000, truncates to 0, V=1 --- */
	movl	$6,r11
	movl	$0x100,r5
	mulw3	r5,r5,r6
	jvc	fail			/* V set: the product does not fit a word */
	jneq	fail			/* Z set: the low word is 0 */
	jcs	fail			/* C clear: MUL always clears C */

	/* --- 7: divw3 ordinary: 100 / 7 = 14 --- */
	movl	$7,r11
	movl	$100,r7
	divw3	$7,r7,r8
	jvs	fail			/* V clear */
	jcs	fail			/* C clear */
	cmpw	r8,$14
	jneq	fail

	/* --- 8: divw2 word min/-1 overflows: 0x8000 / -1 -> V=1 --- */
	movl	$8,r11
	movl	$0x8000,r9
	divw2	$-1,r9
	jvc	fail			/* V set (the word minimum, not just INT_MIN) */

	/* --- 9: bisw2 sets bits, V<-0, and C is PRESERVED --- */
	movl	$9,r11
	movl	$0x0f0f,r0
	cmpl	$3,$5			/* seed C=1 (3 <u 5) */
	bisw2	$0xf0f0,r0
	jcc	fail			/* C must survive a logical op */
	jvs	fail			/* V cleared */
	jgeq	fail			/* N set: 0xffff */
	cmpw	r0,$0xffff
	jneq	fail

	/* --- 10: bicw3 clears bits; C still preserved (seeded 0 this time) --- */
	movl	$10,r11
	movl	$0xffff,r1
	cmpl	$5,$3			/* seed C=0 */
	bicw3	$0x0f0f,r1,r2		/* r2 = r1 AND NOT 0x0f0f */
	jcs	fail			/* C still clear */
	jvs	fail
	cmpw	r2,$0xf0f0
	jneq	fail

	/* --- 11: xorw3 and xorb3 --- */
	movl	$11,r11
	movl	$0xff00,r3
	xorw3	$0x0ff0,r3,r4
	cmpw	r4,$0xf0f0
	jneq	fail
	movl	$0xf0,r5
	xorb3	$0x0f,r5,r6
	jgeq	fail			/* N from XORB3 itself: 0xff is negative as a
					 * byte.  Checked BEFORE the compare below,
					 * which would overwrite the codes. */
	cmpb	r6,$0xff
	jneq	fail

	/* --- 12: incb overflows the byte: 0x7f + 1 -> 0x80, N=1 V=1 --- */
	movl	$12,r11
	movl	$0x7f,r7
	incb	r7
	jvc	fail			/* V set */
	jgeq	fail			/* N set */
	cmpb	r7,$0x80
	jneq	fail

	/* --- 13: decb overflows the other way: 0x80 - 1 -> 0x7f, V=1 N=0 --- */
	movl	$13,r11
	movl	$0x80,r8
	decb	r8
	jvc	fail			/* V set */
	jlss	fail			/* N clear */
	cmpb	r8,$0x7f
	jneq	fail

	/* --- 14: mnegw of the word minimum overflows; C set (result nonzero) --- */
	movl	$14,r11
	movl	$0x8000,r9
	mnegw	r9,r10
	jvc	fail			/* V set: -(-32768) is not representable */
	jcc	fail			/* C set: the result is nonzero */
	cmpw	r10,$0x8000
	jneq	fail

	/* --- 15: mnegw of zero: Z set, C CLEAR (the one case that clears it) --- */
	movl	$15,r11
	clrl	r0
	mnegw	r0,r1
	jneq	fail			/* Z set */
	jcs	fail			/* C clear */
	jvs	fail

	/* --- 16: pushr/popr round-trip a register set through the stack --- */
	movl	$16,r11
	movl	$0x1111,r0
	movl	$0x2222,r1
	movl	$0x3333,r2
	pushr	$7			/* r0,r1,r2 */
	movl	$0,r0
	movl	$0,r1
	movl	$0,r2
	popr	$7
	cmpl	r0,$0x1111
	jneq	fail
	cmpl	r1,$0x2222
	jneq	fail
	cmpl	r2,$0x3333
	jneq	fail

	/* --- 17: bbsc/bbcs set-and-clear branch-on-bit forms --- */
	movl	$17,r11
	movl	$0,r3
	bbsc	$4,r3,1f		/* bit 4 clear -> no branch; bit CLEARED */
	brb	2f
1:	brw	fail			/* must not branch: the bit was clear */
2:	bitl	$0x10,r3
	jneq	fail			/* still clear */
	movl	$0x10,r4
	bbcs	$4,r4,3f		/* bit 4 SET -> no branch; bit SET */
	brb	4f
3:	brw	fail
4:	bitl	$0x10,r4
	jeql	fail			/* still set */

	/* --- 18: movpsl reports the condition codes in its low four bits --- */
	movl	$18,r11
	bicpsw	$0xf
	bispsw	$0xf			/* N=Z=V=C=1 */
	movpsl	r5
	bicl2	$0xfffffff0,r5
	cmpl	r5,$0xf
	jneq	fail

	/* --- 19: callg passes its argument list BY ADDRESS (a different path
	 * from calls, which pushes; calls is covered, callg was not) --- */
	movl	$19,r11
	movl	$2,gargs		/* argc */
	movl	$100,gargs+4
	movl	$23,gargs+8
	callg	gargs,gsub
	cmpl	r0,$123
	jneq	fail

	/* --- 20: the two-operand D_floating forms (dst OP= src) --- */
	movl	$20,r11
	cvtld	$10,r0
	cvtld	$3,r2
	subd2	r2,r0			/* 10 - 3 */
	cvtdl	r0,r4
	cmpl	r4,$7
	jneq	fail
	cvtld	$6,r0
	cvtld	$7,r2
	muld2	r2,r0			/* 6 * 7 */
	cvtdl	r0,r4
	cmpl	r4,$42
	jneq	fail
	cvtld	$84,r0
	cvtld	$2,r2
	divd2	r2,r0			/* 84 / 2 */
	cvtdl	r0,r4
	cmpl	r4,$42
	jneq	fail

	/* --- 21: movo / clro move and clear a full octaword (16 bytes) --- */
	movl	$21,r11
	movl	$0x11111111,ob
	movl	$0x22222222,ob+4
	movl	$0x33333333,ob+8
	movl	$0x44444444,ob+12
	movo	ob,ob2
	cmpl	ob2,$0x11111111
	jneq	fail
	cmpl	ob2+4,$0x22222222
	jneq	fail
	cmpl	ob2+8,$0x33333333
	jneq	fail
	cmpl	ob2+12,$0x44444444
	jneq	fail
	clro	ob2
	tstl	ob2
	jneq	fail
	tstl	ob2+12
	jneq	fail

	/* --- 22: integer <-> G_floating converts round-trip --- */
	movl	$22,r11
	cvtbg	$100,r0			/* 100.0 in G */
	cvtgb	r0,r2
	cmpb	r2,$100
	jneq	fail
	cvtwg	$1000,r0
	cvtgw	r0,r2
	cmpw	r2,$1000
	jneq	fail
	cvtlg	$70000,r0		/* beyond a word, to exercise the long form */
	cvtrgl	r0,r2
	cmpl	r2,$70000
	jneq	fail

	/* --- 23: integer <-> H_floating converts round-trip --- */
	movl	$23,r11
	cvtbh	$50,r0			/* 50.0 in H (r0..r3) */
	cvthb	r0,r4
	cmpb	r4,$50
	jneq	fail
	cvtwh	$3000,r0
	cvthw	r0,r4
	cmpw	r4,$3000
	jneq	fail
	cvtlh	$500000,r0
	cvtrhl	r0,r4
	cmpl	r4,$500000
	jneq	fail

	/* --- 24: the remaining word-logical forms -- bisw3, bicw2, xorw2.  Each
	 * pair had only one of its two forms covered, and the two forms are
	 * separate arms in the interpreter: the 2-operand reads and writes the
	 * same specifier, the 3-operand writes a third.  Carry must survive all
	 * three, and each must leave the register's upper word alone. --- */
	movl	$24,r11
	movl	$0x12340f0f,r0
	cmpl	$3,$5			/* seed C=1 */
	bisw3	$0xf0f0,r0,r1
	jcc	fail			/* C preserved */
	jvs	fail			/* V cleared */
	cmpw	r1,$0xffff
	jneq	fail

	movl	$0x1234ffff,r2
	cmpl	$5,$3			/* seed C=0 */
	bicw2	$0x0f0f,r2
	jcs	fail
	jvs	fail
	cmpw	r2,$0xf0f0
	jneq	fail
	cmpl	r2,$0x1234f0f0		/* the upper word untouched */
	jneq	fail

	movl	$0x1234ff00,r3
	cmpl	$3,$5			/* seed C=1 */
	xorw2	$0x0ff0,r3
	jcc	fail
	jvs	fail
	cmpl	r3,$0x1234f0f0
	jneq	fail

	movl	$3,al			/* write(1,"ok\n",3) */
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

	/* callee for the callg test: sums its two arguments */
gsub:	.word	0
	movl	4(ap),r0
	addl2	8(ap),r0
	ret

	.data
al:	.long	0,0,0,0,0
gargs:	.long	0,0,0
	.align	2
ob:	.long	0,0,0,0
ob2:	.long	0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
