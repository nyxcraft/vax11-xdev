/* ashl/ashq V-flag regression probe.
 *
 * VAX ASHL/ASHQ set V on a LEFT-shift overflow (significant bits shifted out),
 * and clear V on a right shift or zero count; they always clear C.  apsim used
 * to hard-code V=0 for both -- this pins the corrected behaviour.  V is checked
 * with jvs/jvc immediately after the shift, BEFORE the result cmpl clobbers the
 * condition codes.  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ashl left, no overflow: 1 << 4 = 16, V clear */
	movl	$1,r11
	ashl	$4,$1,r0
	jvs	fail
	cmpl	r0,$16
	jneq	fail

	/* ashl left, overflow: 0x08000000 << 4 = 0x80000000 (value 2^31 doesn't
	   fit signed 32), V set */
	movl	$2,r11
	ashl	$4,$0x08000000,r0
	jvc	fail
	cmpl	r0,$0x80000000
	jneq	fail

	/* ashl left into INT_MIN exactly: 0xc0000000 << 1 = 0x80000000
	   (-2^30 * 2 = -2^31, representable), V clear */
	movl	$3,r11
	ashl	$1,$0xc0000000,r0
	jvs	fail
	cmpl	r0,$0x80000000
	jneq	fail

	/* ashl INT_MIN << 1 overflows -> 0, V set */
	movl	$4,r11
	ashl	$1,$0x80000000,r0
	jvc	fail
	tstl	r0
	jneq	fail

	/* ashl count>=32 of nonzero -> 0, V set */
	movl	$5,r11
	ashl	$35,$1,r0
	jvc	fail
	tstl	r0
	jneq	fail

	/* ashl right shift never overflows: 0x100 >> 2 = 0x40, V clear */
	movl	$6,r11
	ashl	$-2,$0x100,r0
	jvs	fail
	cmpl	r0,$0x40
	jneq	fail

	/* ashl zero count: 5, V clear */
	movl	$7,r11
	ashl	$0,$5,r0
	jvs	fail
	cmpl	r0,$5
	jneq	fail

	/* ashq left, no overflow: quad 1 << 4 = 16, V clear */
	movl	$8,r11
	movl	$1,r2
	clrl	r3
	ashq	$4,r2,r0
	jvs	fail
	cmpl	r0,$16
	jneq	fail
	tstl	r1
	jneq	fail

	/* ashq left overflow: quad 16 << 60 = 2^64 -> 0, V set */
	movl	$9,r11
	movl	$0x10,r2
	clrl	r3
	ashq	$60,r2,r0
	jvc	fail

	/* ashq right shift: quad 256 >> 4 = 16, V clear */
	movl	$10,r11
	movl	$0x100,r2
	clrl	r3
	ashq	$-4,r2,r0
	jvs	fail
	cmpl	r0,$16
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
fail:	movl	r11,r0
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
