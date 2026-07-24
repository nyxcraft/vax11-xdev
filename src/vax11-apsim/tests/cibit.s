/* cibit.s -- self-checking probe for VARIABLE-BIT-FIELD, QUEUE, and
 * BIT-BRANCH instructions.  Every expected value below is derived by hand
 * (see comments), NOT copied from apsim output.  Prints exactly "ok" on
 * success; on failure exits with status == r11 (the failing test id).
 *
 * Field operand order (confirmed in ../common/instrs):
 *   extv/extzv  pos.rl, size.rb, base.vb, dst.wl   (extv sign-extends)
 *   insv        src.rl, pos.rl,  size.rb, base.vb
 *   ffs/ffc     start.rl, size.rb, base.vb, findpos.wl
 *   cmpv/cmpzv  pos.rl, size.rb, base.vb, src.rl   (cmpv sign-extends field)
 *   bbs/bbc     pos.rl, base.vb, disp.bb
 *   insque entry,pred (abs links flink@0/blink@4); remque entry,dst
 *   insqhi/insqti/remqhi/remqti  (self-relative, interlocked)
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ---- extv / extzv (extract) ---- */
	/* T1: extzv 4,4 of 0x000000F0 -> bits4..7 = 0xF, zero-extended */
	movl	$1,r11
	extzv	$4,$4,bfF0,r0
	cmpl	r0,$0xf
	jneq	fail

	/* T2: extv 4,4 of 0x000000F0 -> field 0xF, top bit set -> sign-extend -> -1 */
	movl	$2,r11
	extv	$4,$4,bfF0,r0
	cmpl	r0,$0xffffffff
	jneq	fail

	/* T3: extzv 0,8 of 0x000000FF -> 0xFF (zero-extended) */
	movl	$3,r11
	extzv	$0,$8,bfFF,r0
	cmpl	r0,$0xff
	jneq	fail

	/* T4: extv 0,8 of 0x000000FF -> field 0xFF, top bit set -> -1 */
	movl	$4,r11
	extv	$0,$8,bfFF,r0
	cmpl	r0,$0xffffffff
	jneq	fail

	/* ---- insv (insert) ---- */
	/* T5: insv 0xA into bits4..7 of 0 -> 0x000000A0 */
	movl	$5,r11
	insv	$0xa,$4,$4,bf
	movl	bf,r1
	cmpl	r1,$0xa0
	jneq	fail

	/* T6: insv 0xF into bits8..11 of 0x12345678 -> 0x12345F78 */
	movl	$6,r11
	insv	$0xf,$8,$4,bf2
	movl	bf2,r1
	cmpl	r1,$0x12345f78
	jneq	fail

	/* ---- ffs / ffc (find first set / clear) ---- */
	/* T7: ffs 0,32 of 0x00000100 -> position 8, Z clear (found) */
	movl	$7,r11
	ffs	$0,$32,bf100,r0
	jeql	fail			/* found -> Z must be 0 */
	cmpl	r0,$8
	jneq	fail

	/* T8: ffc 0,32 of 0xFFFFFEFF -> first clear bit at position 8 */
	movl	$8,r11
	ffc	$0,$32,bffe,r0
	jeql	fail
	cmpl	r0,$8
	jneq	fail

	/* T9: ffs 0,32 of 0 -> no set bit, findpos = 0+32 = 32, Z set */
	movl	$9,r11
	ffs	$0,$32,bfzero,r0
	jneq	fail			/* none found -> Z must be 1 */
	cmpl	r0,$32
	jneq	fail

	/* ---- cmpv / cmpzv (compare field) ---- */
	/* T10: cmpzv 4,4 of 0xF0 (=15) vs 15 -> equal */
	movl	$10,r11
	cmpzv	$4,$4,bfF0,$0xf
	jneq	fail

	/* T11: cmpzv 4,4 of 0xF0 (=15) vs 5 -> field greater */
	movl	$11,r11
	cmpzv	$4,$4,bfF0,$5
	jleq	fail			/* 15 > 5 */

	/* T12: cmpv 4,4 of 0xF0 (sign-extended = -1) vs -1 -> equal */
	movl	$12,r11
	cmpv	$4,$4,bfF0,$0xffffffff
	jneq	fail

	/* T13: cmpv 4,4 of 0xF0 (= -1) vs 0 -> field less */
	movl	$13,r11
	cmpv	$4,$4,bfF0,$0
	jgeq	fail			/* -1 < 0 */

	/* ---- bbs / bbc (branch on bit, no side effect) ; bb = 0x08 ---- */
	/* T14: bbs 3,bb -> bit3 set -> branch TAKEN -> r10=1 */
	movl	$14,r11
	clrl	r10
	bbs	$3,bb,t14
	jbr	a14
t14:	movl	$1,r10
a14:	cmpl	r10,$1
	jneq	fail

	/* T15: bbc 3,bb -> bit3 set -> branch NOT taken -> r10=0 */
	movl	$15,r11
	clrl	r10
	bbc	$3,bb,t15
	jbr	a15
t15:	movl	$1,r10
a15:	tstl	r10
	jneq	fail

	/* T16: bbs 2,bb -> bit2 clear -> branch NOT taken -> r10=0 */
	movl	$16,r11
	clrl	r10
	bbs	$2,bb,t16
	jbr	a16
t16:	movl	$1,r10
a16:	tstl	r10
	jneq	fail

	/* T17: bbc 2,bb -> bit2 clear -> branch TAKEN -> r10=1 */
	movl	$17,r11
	clrl	r10
	bbc	$2,bb,t17
	jbr	a17
t17:	movl	$1,r10
a17:	cmpl	r10,$1
	jneq	fail

	/* ---- bbss / bbcc / bbssi / bbcci (branch + set/clear) ; bs starts 0 ---- */
	/* T18: bbss 4,bs : bit4 clear -> NOT taken; side effect sets bit4 -> bs=0x10 */
	movl	$18,r11
	clrl	r10
	bbss	$4,bs,t18
	jbr	a18
t18:	movl	$1,r10
a18:	tstl	r10
	jneq	fail			/* not taken */
	movl	bs,r1
	cmpl	r1,$0x10
	jneq	fail			/* bit4 now set */

	/* T19: bbcc 4,bs : bit4 set -> NOT taken; clears bit4 -> bs=0 */
	movl	$19,r11
	clrl	r10
	bbcc	$4,bs,t19
	jbr	a19
t19:	movl	$1,r10
a19:	tstl	r10
	jneq	fail
	movl	bs,r1
	tstl	r1
	jneq	fail			/* bit4 cleared */

	/* T20: bbssi 3,bs : bit3 clear -> NOT taken; sets bit3 -> bs=0x08 */
	movl	$20,r11
	clrl	r10
	bbssi	$3,bs,t20
	jbr	a20
t20:	movl	$1,r10
a20:	tstl	r10
	jneq	fail
	movl	bs,r1
	cmpl	r1,$0x8
	jneq	fail			/* bit3 now set */

	/* T21: bbssi 3,bs : bit3 set -> TAKEN; bit stays set -> bs=0x08 */
	movl	$21,r11
	clrl	r10
	bbssi	$3,bs,t21
	jbr	a21
t21:	movl	$1,r10
a21:	cmpl	r10,$1
	jneq	fail			/* taken */
	movl	bs,r1
	cmpl	r1,$0x8
	jneq	fail			/* still set */

	/* T22: bbcci 3,bs : bit3 set -> NOT taken; clears bit3 -> bs=0 */
	movl	$22,r11
	clrl	r10
	bbcci	$3,bs,t22
	jbr	a22
t22:	movl	$1,r10
a22:	tstl	r10
	jneq	fail
	movl	bs,r1
	tstl	r1
	jneq	fail			/* bit3 cleared */

	/* T23: bbcci 3,bs : bit3 clear -> TAKEN; stays clear -> bs=0 */
	movl	$23,r11
	clrl	r10
	bbcci	$3,bs,t23
	jbr	a23
t23:	movl	$1,r10
a23:	cmpl	r10,$1
	jneq	fail			/* taken */
	movl	bs,r1
	tstl	r1
	jneq	fail			/* still clear */

	/* ---- blbs / blbc (branch on low bit) ---- */
	/* T24: blbs r5(=1) -> bit0 set -> TAKEN */
	movl	$24,r11
	movl	$1,r5
	clrl	r10
	blbs	r5,t24
	jbr	a24
t24:	movl	$1,r10
a24:	cmpl	r10,$1
	jneq	fail

	/* T25: blbs r5(=2) -> bit0 clear -> NOT taken */
	movl	$25,r11
	movl	$2,r5
	clrl	r10
	blbs	r5,t25
	jbr	a25
t25:	movl	$1,r10
a25:	tstl	r10
	jneq	fail

	/* T26: blbc r5(=2) -> bit0 clear -> TAKEN */
	movl	$26,r11
	movl	$2,r5
	clrl	r10
	blbc	r5,t26
	jbr	a26
t26:	movl	$1,r10
a26:	cmpl	r10,$1
	jneq	fail

	/* ---- insque / remque (absolute doubly-linked) ---- */
	/* Seed qa as a 1-node circular list: qa.flink=qa, qa.blink=qa */
	movab	qa,r1			/* r1 = &qa (kept through T27-T29) */
	movl	r1,qa
	movl	r1,qa+4

	/* T27: insque qb,qa -> insert qb after qa.  Expect circular qa<->qb:
	 *   qa.flink=qb qa.blink=qb  qb.flink=qa qb.blink=qa */
	movl	$27,r11
	insque	qb,qa
	movab	qb,r2			/* r2 = &qb */
	movl	qa,r3
	cmpl	r3,r2
	jneq	fail			/* qa.flink == qb */
	movl	qa+4,r3
	cmpl	r3,r2
	jneq	fail			/* qa.blink == qb */
	movl	qb,r3
	cmpl	r3,r1
	jneq	fail			/* qb.flink == qa */
	movl	qb+4,r3
	cmpl	r3,r1
	jneq	fail			/* qb.blink == qa */

	/* T28: insque qc,qa -> insert qc after qa.  List qa<->qc<->qb<->qa:
	 *   qa.flink=qc  qc.blink=qa  qc.flink=qb  qb.blink=qc */
	movl	$28,r11
	insque	qc,qa
	movab	qc,r4			/* r4 = &qc */
	movl	qa,r3
	cmpl	r3,r4
	jneq	fail			/* qa.flink == qc */
	movl	qc+4,r3
	cmpl	r3,r1
	jneq	fail			/* qc.blink == qa */
	movl	qc,r3
	cmpl	r3,r2
	jneq	fail			/* qc.flink == qb */
	movl	qb+4,r3
	cmpl	r3,r4
	jneq	fail			/* qb.blink == qc */

	/* T29: remque qc,r0 -> unlink qc.  Back to qa<->qb<->qa; r0 = &qc:
	 *   qa.flink=qb  qb.blink=qa */
	movl	$29,r11
	remque	qc,r0
	cmpl	r0,r4
	jneq	fail			/* removed node addr == qc */
	movl	qa,r3
	cmpl	r3,r2
	jneq	fail			/* qa.flink == qb */
	movl	qb+4,r3
	cmpl	r3,r1
	jneq	fail			/* qb.blink == qa */

	/* ---- insqhi / insqti / remqhi / remqti (self-relative interlocked) ----
	 * Header qh {fwd@0,bwd@4} starts empty (0,0).  Links are signed byte
	 * displacements relative to the link's own address. */
	/* T30: insqhi qe1,qh into EMPTY header.
	 *   Z set (header was empty).  qh.fwd = qe1-qh (single element). */
	movl	$30,r11
	insqhi	qe1,qh
	jneq	fail			/* was empty -> Z=1 */
	movab	qh,r1
	movab	qe1,r2
	subl3	r1,r2,r3		/* r3 = qe1 - qh */
	movl	qh,r6
	cmpl	r6,r3
	jneq	fail			/* qh.fwd == qe1-qh */

	/* T31: insqhi qe2,qh -> new head qe2.  Z clear (was non-empty).
	 *   qh.fwd = qe2-qh. */
	movl	$31,r11
	insqhi	qe2,qh
	jeql	fail			/* was non-empty -> Z=0 */
	movab	qh,r1
	movab	qe2,r2
	subl3	r1,r2,r3		/* r3 = qe2 - qh */
	movl	qh,r6
	cmpl	r6,r3
	jneq	fail			/* qh.fwd == qe2-qh */

	/* T32: remqhi qh,r0 -> removes head qe2.  New head qe1, so qh.fwd=qe1-qh. */
	movl	$32,r11
	remqhi	qh,r0
	movab	qe2,r2
	cmpl	r0,r2
	jneq	fail			/* removed == qe2 */
	movab	qh,r1
	movab	qe1,r2
	subl3	r1,r2,r3		/* r3 = qe1 - qh */
	movl	qh,r6
	cmpl	r6,r3
	jneq	fail			/* qh.fwd == qe1-qh */

	/* T33: remqti qh,r0 -> removes tail qe1.  Header now empty (Z set, qh.fwd=0). */
	movl	$33,r11
	remqti	qh,r0
	jneq	fail			/* empty afterwards -> Z=1 */
	movab	qe1,r2
	cmpl	r0,r2
	jneq	fail			/* removed == qe1 */
	tstl	qh
	jneq	fail			/* qh.fwd == 0 (empty) */

	/* ---- all passed: write(1,"ok\n",3), exit(0) ---- */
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
bfF0:	.long	0x000000f0		/* extv/extzv/cmpv/cmpzv source field */
bfFF:	.long	0x000000ff
bf:	.long	0			/* insv target -> 0x000000a0 */
bf2:	.long	0x12345678		/* insv target -> 0x12345f78 */
bf100:	.long	0x00000100		/* ffs -> pos 8 */
bffe:	.long	0xfffffeff		/* ffc -> pos 8 */
bfzero:	.long	0			/* ffs -> none, pos 32 */
bb:	.long	0x00000008		/* bbs/bbc: bit3 set, bit2 clear */
bs:	.long	0			/* bbss/bbcc/bbssi/bbcci mutable base */
qa:	.long	0,0			/* absolute queue nodes {flink,blink} */
qb:	.long	0,0
qc:	.long	0,0
qh:	.long	0,0			/* self-relative header {fwd,bwd} */
qe1:	.long	0,0
qe2:	.long	0,0
