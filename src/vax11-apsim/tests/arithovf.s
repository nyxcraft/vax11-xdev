/* Integer overflow / two's-complement wrap probe.
 *
 * Pins the observable VAX behaviour that -fwrapv guarantees: a signed
 * add/sub/mul at the overflow boundary must produce the two's-complement
 * WRAPPED result AND set V.  The current ALU computes these with int64_t
 * intermediates (which never overflow for 32-bit operands), so this passes
 * with or without -fwrapv today -- it is a tripwire.  If the ALU is ever
 * rewritten with narrow signed types (int32_t a+b, overflow-check via signed
 * comparison) and built WITHOUT -fwrapv, the compiler may assume the overflow
 * cannot happen and drop the V computation or mis-wrap the result; this probe
 * then fails instead of silently emulating VAX arithmetic wrong.  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* addl2: 0x7fffffff + 1 -> 0x80000000, V=1, N=1 (negative) */
	movl	$0x7fffffff,r0
	addl2	$1,r0
	jvc	fail
	jgeq	fail			/* result must be negative (N set) */
	cmpl	r0,$0x80000000
	jneq	fail

	/* subl2: 0x80000000 - 1 -> 0x7fffffff, V=1, N=0 (positive) */
	movl	$0x80000000,r0
	subl2	$1,r0
	jvc	fail
	jlss	fail			/* result must be positive (N clear) */
	cmpl	r0,$0x7fffffff
	jneq	fail

	/* mull2: 0x10000 * 0x10000 = 2^32 -> low longword 0, V=1, Z=1 */
	movl	$0x10000,r0
	mull2	$0x10000,r0
	jvc	fail
	jneq	fail			/* low result must be 0 (Z set) */

	/* negate INT_MIN: mnegl 0x80000000 -> 0x80000000, V=1 (no positive twin) */
	mnegl	$0x80000000,r0
	jvc	fail
	cmpl	r0,$0x80000000
	jneq	fail

	/* byte context: addb2 0x7f + 1 -> 0x80, V=1 (overflow is per-type width) */
	movl	$0x7f,r0
	addb2	$1,r0
	jvc	fail

	/* control: NO overflow, 3 + 2 = 5, V must be CLEAR */
	movl	$3,r0
	addl2	$2,r0
	jvs	fail
	cmpl	r0,$5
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
