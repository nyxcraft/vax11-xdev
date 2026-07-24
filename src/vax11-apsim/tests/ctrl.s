/* Control-flow / loop instruction probe.
 *
 * Self-checking: every instruction produces a value we independently know,
 * and a mismatch jumps to `fail` (which exits nonzero with r11 = the failing
 * test id).  On success prints exactly "ok".  Instructions exercised:
 *   loops:   sobgtr sobgeq aoblss aobleq acbl acbb acbw
 *   dispatch:caseb casew casel  index
 *   sub:     bsbb bsbw jsb rsb
 *   uncond:  brb brw jmp
 *   cond:    bgtr bgeq blss bleq beql bneq bcc bcs bvc bvs bgtru blequ
 *
 * RULES honoured: far jumps to `fail` use the jXXX JUMP forms; loop
 * back-branches and the marker-check short branches (bXX/brb/brw) use the
 * real branch instructions under test.  r11 = test id, r10 = path marker.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ---- test 1: sobgtr runs the body exactly 5 times ---- */
	movl	$1,r11
	movl	$5,r0
	clrl	r1
t1:	incl	r1
	sobgtr	r0,t1
	cmpl	r1,$5			/* body ran 5 times */
	jneq	fail
	tstl	r0			/* counter left at 0 */
	jneq	fail

	/* ---- test 2: sobgeq edge -- start 5 runs 6 times, ends at -1 ---- */
	movl	$2,r11
	movl	$5,r0
	clrl	r1
t2:	incl	r1
	sobgeq	r0,t2
	cmpl	r1,$6
	jneq	fail
	cmpl	r0,$-1
	jneq	fail

	/* ---- test 3: aoblss $10,r0 (start 0) -> 10 iterations ---- */
	movl	$3,r11
	clrl	r0
	clrl	r1
t3:	incl	r1
	aoblss	$10,r0,t3
	cmpl	r1,$10
	jneq	fail
	cmpl	r0,$10
	jneq	fail

	/* ---- test 4: aobleq $10,r0 edge -> 11 iterations, ends at 11 ---- */
	movl	$4,r11
	clrl	r0
	clrl	r1
t4:	incl	r1
	aobleq	$10,r0,t4
	cmpl	r1,$11
	jneq	fail
	cmpl	r0,$11
	jneq	fail

	/* ---- test 5: acbl limit=10 add=+2 idx=0 -> 6 bodies, idx ends 12 -- */
	movl	$5,r11
	clrl	r2
	clrl	r1
t5:	incl	r1
	acbl	$10,$2,r2,t5
	cmpl	r1,$6
	jneq	fail
	cmpl	r2,$12
	jneq	fail

	/* ---- test 6: acbl with NEGATIVE add (idx>=limit path) ---------- */
	/* limit=0 add=-2 idx=10 -> 6 bodies, idx ends -2 */
	movl	$6,r11
	movl	$10,r2
	clrl	r1
t6:	incl	r1
	acbl	$0,$-2,r2,t6
	cmpl	r1,$6
	jneq	fail
	cmpl	r2,$-2
	jneq	fail

	/* ---- test 7: acbb limit=6 add=+1 idx=0 -> 7 bodies, idx ends 7 -- */
	movl	$7,r11
	clrl	r3
	clrl	r1
t7:	incl	r1
	acbb	$6,$1,r3,t7
	cmpl	r1,$7
	jneq	fail
	cmpl	r3,$7
	jneq	fail

	/* ---- test 8: acbw limit=5 add=+1 idx=0 -> 6 bodies, idx ends 6 -- */
	movl	$8,r11
	clrl	r4
	clrl	r1
t8:	incl	r1
	acbw	$5,$1,r4,t8
	cmpl	r1,$6
	jneq	fail
	cmpl	r4,$6
	jneq	fail

	/* ---- test 9: caseb dispatch, selectors 0..3 (3 is out-of-range) - */
	/* Drive the same caseb 4 times; record each landing marker into an
	 * array indexed by the selector, then check all four.            */
	movl	$9,r11
	clrl	r5
csloop:	movl	r5,r0
	caseb	r0,$0,$2		/* base 0, limit 2 -> valid idx 0,1,2 */
cstab:	.word	cs0-cstab
	.word	cs1-cstab
	.word	cs2-cstab
	movl	$99,r10			/* out-of-range falls through to here */
	brb	csst
cs0:	movl	$100,r10
	brb	csst
cs1:	movl	$101,r10
	brb	csst
cs2:	movl	$102,r10
csst:	movl	r10,csres[r5]		/* store landing marker for this selector */
	aoblss	$4,r5,csloop		/* selectors 0,1,2,3 */
	cmpl	csres,$100		/* selector 0 -> cs0 */
	jneq	fail
	cmpl	csres+4,$101		/* selector 1 -> cs1 */
	jneq	fail
	cmpl	csres+8,$102		/* selector 2 -> cs2 */
	jneq	fail
	cmpl	csres+12,$99		/* selector 3 -> out of range */
	jneq	fail

	/* ---- test 10: casew in-range (selector 1) ---- */
	movl	$10,r11
	movl	$1,r0
	casew	r0,$0,$2
cwtab:	.word	cw0-cwtab
	.word	cw1-cwtab
	.word	cw2-cwtab
	movl	$9,r10
	brb	cwj
cw0:	movl	$20,r10
	brb	cwj
cw1:	movl	$21,r10
	brb	cwj
cw2:	movl	$22,r10
cwj:	cmpl	r10,$21
	jneq	fail

	/* ---- test 11: casel out-of-range (selector 5) falls through ---- */
	movl	$11,r11
	movl	$5,r0
	casel	r0,$0,$2
cltab:	.word	cl0-cltab
	.word	cl1-cltab
	.word	cl2-cltab
	movl	$30,r10			/* out of range -> here */
	brb	clj
cl0:	movl	$31,r10
	brb	clj
cl1:	movl	$32,r10
	brb	clj
cl2:	movl	$33,r10
clj:	cmpl	r10,$30
	jneq	fail

	/* ---- test 12: index subscript calc  out=(in+sub)*size ---- */
	movl	$12,r11
	movl	$3,r0
	index	r0,$0,$10,$4,$0,r1	/* (0+3)*4 = 12 */
	cmpl	r1,$12
	jneq	fail
	movl	$2,r0
	index	r0,$0,$10,$1,$5,r1	/* (5+2)*1 = 7 */
	cmpl	r1,$7
	jneq	fail

	/* ---- test 13: bsbb / jsb / bsbw + rsb subroutine ---- */
	movl	$13,r11
	brb	aftsub			/* skip the subroutine body (tests brb) */
setr2:	movl	$0x1234,r2
	rsb
aftsub:	clrl	r2
	bsbb	setr2			/* byte-displacement call */
	cmpl	r2,$0x1234
	jneq	fail
	clrl	r2
	jsb	setr2			/* jsb (absolute) call */
	cmpl	r2,$0x1234
	jneq	fail
	clrl	r2
	bsbw	setr2			/* word-displacement call */
	cmpl	r2,$0x1234
	jneq	fail

	/* ---- test 14: brw over a poison ---- */
	movl	$14,r11
	clrl	r10
	brw	brwok
	movl	$1,r10			/* poison, must be skipped */
brwok:	tstl	r10
	jneq	fail

	/* ---- test 15: jmp over a poison ---- */
	movl	$15,r11
	clrl	r10
	jmp	jmpok
	movl	$1,r10			/* poison, must be skipped */
jmpok:	tstl	r10
	jneq	fail

	/* ---- test 16: conditional branches, each verified by direction ---- */
	/* marker idiom: taken path -> r10=1, fall-through -> r10=2 */
	movl	$16,r11

	/* bgtr: 5>3 -> taken */
	cmpl	$5,$3
	bgtr	bgtr_t
	movl	$2,r10
	brb	bgtr_j
bgtr_t:	movl	$1,r10
bgtr_j:	cmpl	r10,$1
	jneq	fail

	/* bgeq: 3 vs 5 -> N=1 -> NOT taken */
	cmpl	$3,$5
	bgeq	bgeq_t
	movl	$2,r10
	brb	bgeq_j
bgeq_t:	movl	$1,r10
bgeq_j:	cmpl	r10,$2
	jneq	fail

	/* blss: 3<5 -> taken */
	cmpl	$3,$5
	blss	blss_t
	movl	$2,r10
	brb	blss_j
blss_t:	movl	$1,r10
blss_j:	cmpl	r10,$1
	jneq	fail

	/* bleq: 5 vs 3 -> N=0,Z=0 -> NOT taken */
	cmpl	$5,$3
	bleq	bleq_t
	movl	$2,r10
	brb	bleq_j
bleq_t:	movl	$1,r10
bleq_j:	cmpl	r10,$2
	jneq	fail

	/* beql: 7==7 -> taken */
	cmpl	$7,$7
	beql	beql_t
	movl	$2,r10
	brb	beql_j
beql_t:	movl	$1,r10
beql_j:	cmpl	r10,$1
	jneq	fail

	/* bneq: 5!=3 -> taken */
	cmpl	$5,$3
	bneq	bneq_t
	movl	$2,r10
	brb	bneq_j
bneq_t:	movl	$1,r10
bneq_j:	cmpl	r10,$1
	jneq	fail

	/* bcc: 5 vs 3 -> C=0 -> taken (bcc == bgequ) */
	cmpl	$5,$3
	bcc	bcc_t
	movl	$2,r10
	brb	bcc_j
bcc_t:	movl	$1,r10
bcc_j:	cmpl	r10,$1
	jneq	fail

	/* bcs: 3 vs 5 -> C=1 (3<5 unsigned) -> taken (bcs == blssu) */
	cmpl	$3,$5
	bcs	bcs_t
	movl	$2,r10
	brb	bcs_j
bcs_t:	movl	$1,r10
bcs_j:	cmpl	r10,$1
	jneq	fail

	/* bgtru: 5>3 unsigned -> taken */
	cmpl	$5,$3
	bgtru	bgtru_t
	movl	$2,r10
	brb	bgtru_j
bgtru_t:movl	$1,r10
bgtru_j:cmpl	r10,$1
	jneq	fail

	/* blequ: 3<=5 unsigned -> taken */
	cmpl	$3,$5
	blequ	blequ_t
	movl	$2,r10
	brb	blequ_j
blequ_t:movl	$1,r10
blequ_j:cmpl	r10,$1
	jneq	fail

	/* bvc: 3+2 -> no overflow -> V=0 -> taken */
	movl	$3,r0
	addl2	$2,r0
	bvc	bvc_t
	movl	$2,r10
	brb	bvc_j
bvc_t:	movl	$1,r10
bvc_j:	cmpl	r10,$1
	jneq	fail

	/* bvs: 0x7fffffff+1 -> overflow -> V=1 -> taken */
	movl	$0x7fffffff,r0
	addl2	$1,r0
	bvs	bvs_t
	movl	$2,r10
	brb	bvs_j
bvs_t:	movl	$1,r10
bvs_j:	cmpl	r10,$1
	jneq	fail

	/* ---- all tests passed: write(1,"ok\n",3), exit(0) ---- */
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
csres:	.long	0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
