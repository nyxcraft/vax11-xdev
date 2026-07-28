/* Addressing modes: effective addresses, operand-size scaling, side effects,
 * and the absence of memory references the instruction never makes.
 *
 * The operand decoder is the one place a defect was already proven to live, and
 * it was found by accident rather than by testing: index mode decoded its base
 * with the instruction's own access class, so it LOADED from the un-indexed base
 * address as well.  That is invisible while every guest address reads as zero,
 * which is how apsim used to behave.
 *
 * Now that a guest access to an address that does not exist faults, a spurious
 * reference is directly observable: put the BASE somewhere unmapped and let the
 * INDEX bring the effective address back into a real buffer.  The instruction
 * must touch only base+index*size; touching the base alone is a SIGSEGV.  Check
 * 6 is exactly that, and would have caught the original bug.
 *
 *   1  index scaling follows the operand's DATA TYPE: byte x1, word x2,
 *      long x4, quad x8 -- the field a mis-transcribed instruction table gets
 *      wrong (mnegw and cvtbf both did, and strode the wrong distance)
 *   2  autoincrement advances by the operand size, once
 *   3  autodecrement decrements BEFORE forming the address, once
 *   4  deferred autoincrement advances by 4 -- the POINTER size -- whatever the
 *      operand size is
 *   5  index applies to the FINAL address, after a deferred base is followed
 *   6  no spurious reference to the un-indexed base (the regression above)
 *   7  displacement modes reach the right byte, and a register operand is not
 *      a memory reference at all
 *
 * r11 holds the running test id; on failure it becomes the exit code.  Prints
 * exactly "ok".  Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 1: index scales by the operand's data type --- */
	movl	$1,r11
	movab	arr,r1			/* arr holds 0,1,2,3,... per byte */
	movl	$3,r0
	movb	(r1)[r0],r2		/* byte: arr + 3*1 */
	cmpb	r2,$3
	jneq	fail
	movw	(r1)[r0],r2		/* word: arr + 3*2 = arr+6 */
	cmpw	r2,$0x0706		/* bytes 6,7 little-endian */
	jneq	fail
	movl	(r1)[r0],r2		/* long: arr + 3*4 = arr+12 */
	cmpl	r2,$0x0f0e0d0c		/* bytes 12..15 */
	jneq	fail
	movl	$1,r0
	movq	(r1)[r0],r4		/* quad: arr + 1*8 */
	cmpl	r4,$0x0b0a0908		/* bytes 8..11 */
	jneq	fail
	cmpl	r5,$0x0f0e0d0c		/* bytes 12..15 */
	jneq	fail

	/* --- 2: autoincrement advances by the operand size, exactly once --- */
	movl	$2,r11
	movab	arr,r7			/* r7 = the unmoved base, for the deltas below */
	movab	arr,r1
	movb	(r1)+,r2
	subl3	r7,r1,r3		/* how far did it move? */
	cmpl	r3,$1
	jneq	fail
	movab	arr,r1
	movw	(r1)+,r2
	subl3	r7,r1,r3
	cmpl	r3,$2
	jneq	fail
	movab	arr,r1
	movl	(r1)+,r2
	subl3	r7,r1,r3
	cmpl	r3,$4
	jneq	fail
	movab	arr,r1
	movq	(r1)+,r4
	subl3	r7,r1,r3
	cmpl	r3,$8
	jneq	fail

	/* --- 3: autodecrement happens BEFORE the address is formed --- */
	movl	$3,r11
	movab	arr+8,r1
	movl	-(r1),r2		/* reads arr+4, not arr+8 */
	subl3	r7,r1,r3
	cmpl	r3,$4
	jneq	fail
	cmpl	r2,$0x07060504		/* bytes 4..7 */
	jneq	fail

	/* --- 4: DEFERRED autoincrement advances by 4 (a pointer), not by the
	 * operand size -- a quad operand must still only move the register 4 --- */
	movl	$4,r11
	movab	ptr,r1
	movab	arr,r6
	movl	r6,ptr			/* ptr -> arr */
	movab	ptr,r7
	movq	*(r1)+,r4		/* quadword through a pointer */
	subl3	r7,r1,r3
	cmpl	r3,$4			/* moved by the POINTER size */
	jneq	fail
	cmpl	r4,$0x03020100		/* and it read arr+0..3 */
	jneq	fail

	/* --- 5: index applies AFTER a deferred base is followed --- */
	movl	$5,r11
	movab	arr,r6
	movl	r6,ptr			/* ptr -> arr */
	movl	$2,r0
	movl	*ptr[r0],r2		/* (contents of ptr) + 2*4 = arr+8 */
	cmpl	r2,$0x0b0a0908
	jneq	fail

	/* --- 6: the base alone is NEVER referenced.  The base register points at
	 * unmapped memory; only base + index*4 is a real address, so any read of
	 * the base itself is a SIGSEGV.  This is the regression test for the
	 * spurious-base-load bug. --- */
	movl	$6,r11
	movab	arr,r1
	subl2	$0x10000000,r1		/* base: far below arr, nothing mapped */
	movl	$0x4000000,r0		/* index * 4 == 0x10000000 */
	movl	(r1)[r0],r2		/* effective address is exactly arr */
	cmpl	r2,$0x03020100
	jneq	fail

	/* --- 7: displacement forms, and a register operand is not memory --- */
	movl	$7,r11
	movab	arr,r1
	movl	4(r1),r2		/* byte displacement */
	cmpl	r2,$0x07060504
	jneq	fail
	movl	260(r1),r2		/* word displacement (beyond a signed byte) */
	cmpl	r2,$0xa5a5a5a5
	jneq	fail
	movl	$0x11223344,r3
	movl	r3,r2			/* register mode: no memory touched */
	cmpl	r2,$0x11223344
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

	.data
al:	.long	0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
ptr:	.long	0
	.align	2
	/* arr[i] == i for the first 16 bytes, so an effective address is
	 * identifiable from the value read back */
arr:	.byte	0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	.space	244
	/* at arr+260, for the word-displacement check */
	.long	0xa5a5a5a5
