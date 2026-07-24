/* Packed-decimal + EDITPC self-checking probe.
 *
 * Exercises the VAX packed-decimal instruction group and EDITPC.  Every check
 * is validated against a plain integer by round-tripping through cvtlp (long ->
 * packed) and cvtpl (packed -> long), so the expected values are self-evidently
 * correct and never copied from apsim's own output.  Prints exactly "ok".
 *
 * Register discipline: decimal-string ops and editpc clobber R0-R5, so all
 * persistent state lives in R6-R11.  r11 holds the current test id; on any
 * failure we exit(id) so a non-"ok" run pinpoints the first broken check.
 *
 * Coverage: cvtlp cvtpl addp4 addp6 subp4 subp6 mulp divp cmpp3 cmpp4 ashp
 * cvtps cvtsp editpc.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 1: cvtlp/cvtpl round-trip of 123, len 3 --- */
	movl	$1,r11
	cvtlp	$123,$3,p1
	cvtpl	$3,p1,r0
	cmpl	r0,$123
	jneq	fail

	/* --- 2: negative round-trip, -45 len 2 --- */
	movl	$2,r11
	cvtlp	$-45,$2,p1
	cvtpl	$2,p1,r0
	cmpl	r0,$-45
	jneq	fail

	/* --- 3: zero round-trip, len 3 --- */
	movl	$3,r11
	cvtlp	$0,$3,p1
	cvtpl	$3,p1,r0
	tstl	r0
	jneq	fail

	/* --- 4: larger round-trip, 12345 len 5 --- */
	movl	$4,r11
	cvtlp	$12345,$5,p1
	cvtpl	$5,p1,r0
	cmpl	r0,$12345
	jneq	fail

	/* --- 5: hand-laid packed +123 (0x12,0x3C) reads back as 123 --- */
	movl	$5,r11
	cvtpl	$3,pk123,r0
	cmpl	r0,$123
	jneq	fail

	/* --- 6: hand-laid packed +5 len1 (0x5C) reads back as 5 --- */
	movl	$6,r11
	cvtpl	$1,pk5,r0
	cmpl	r0,$5
	jneq	fail

	/* --- 7: addp4  100 + 23 -> 123 (dst += src) --- */
	movl	$7,r11
	cvtlp	$100,$3,p1
	cvtlp	$23,$3,p2
	addp4	$3,p1,$3,p2
	cvtpl	$3,p2,r0
	cmpl	r0,$123
	jneq	fail

	/* --- 8: subp4  100 - 23 -> 77 (dst -= src) --- */
	movl	$8,r11
	cvtlp	$23,$3,p1
	cvtlp	$100,$3,p2
	subp4	$3,p1,$3,p2
	cvtpl	$3,p2,r0
	cmpl	r0,$77
	jneq	fail

	/* --- 9: addp6  100 + 23 -> 123 (three-operand form) --- */
	movl	$9,r11
	cvtlp	$100,$3,p1
	cvtlp	$23,$3,p2
	addp6	$3,p1,$3,p2,$4,p3
	cvtpl	$4,p3,r0
	cmpl	r0,$123
	jneq	fail

	/* --- 10: subp6  src2-src1: 100 - 23 -> 77 --- */
	movl	$10,r11
	cvtlp	$23,$3,p1
	cvtlp	$100,$3,p2
	subp6	$3,p1,$3,p2,$4,p3
	cvtpl	$4,p3,r0
	cmpl	r0,$77
	jneq	fail

	/* --- 11: mulp  12 * 12 -> 144 --- */
	movl	$11,r11
	cvtlp	$12,$2,p1
	cvtlp	$12,$2,p2
	mulp	$2,p1,$2,p2,$4,p3
	cvtpl	$4,p3,r0
	cmpl	r0,$144
	jneq	fail

	/* --- 12: divp  144 / 12 -> 12 (quo = dividend/divisor) --- */
	movl	$12,r11
	cvtlp	$12,$2,p1
	cvtlp	$144,$3,p2
	divp	$2,p1,$3,p2,$3,p3
	cvtpl	$3,p3,r0
	cmpl	r0,$12
	jneq	fail

	/* --- 13: mulp negative  -12 * 12 -> -144 --- */
	movl	$13,r11
	cvtlp	$-12,$2,p1
	cvtlp	$12,$2,p2
	mulp	$2,p1,$2,p2,$4,p3
	cvtpl	$4,p3,r0
	cmpl	r0,$-144
	jneq	fail

	/* --- 14: cmpp3  equal -> Z set --- */
	movl	$14,r11
	cvtlp	$123,$3,p1
	cvtlp	$123,$3,p2
	cmpp3	$3,p1,p2
	jneq	fail

	/* --- 15: cmpp3  less: 50 < 123 -> N set --- */
	movl	$15,r11
	cvtlp	$50,$3,p1
	cvtlp	$123,$3,p2
	cmpp3	$3,p1,p2
	jgeq	fail			/* fail unless N set (a < b) */

	/* --- 16: cmpp3  greater: 200 > 123 -> N clear, Z clear --- */
	movl	$16,r11
	cvtlp	$200,$3,p1
	cvtlp	$123,$3,p2
	cmpp3	$3,p1,p2
	jleq	fail			/* fail if Z or N */

	/* --- 17: cmpp4  differing lengths, equal: 123(len3) == 123(len4) --- */
	movl	$17,r11
	cvtlp	$123,$3,p1
	cvtlp	$123,$4,p2
	cmpp4	$3,p1,$4,p2
	jneq	fail

	/* --- 18: cmpp4  less: 45(len2) < 123(len4) -> N set --- */
	movl	$18,r11
	cvtlp	$45,$2,p1
	cvtlp	$123,$4,p2
	cmpp4	$2,p1,$4,p2
	jgeq	fail

	/* --- 19: ashp  shift left 1 digit: 123 -> 1230 --- */
	movl	$19,r11
	cvtlp	$123,$3,p1
	ashp	$1,$3,p1,$0,$4,p2
	cvtpl	$4,p2,r0
	cmpl	r0,$1230
	jneq	fail

	/* --- 20: ashp  shift right 1, no round: 123 -> 12 --- */
	movl	$20,r11
	cvtlp	$123,$3,p1
	ashp	$-1,$3,p1,$0,$3,p2
	cvtpl	$3,p2,r0
	cmpl	r0,$12
	jneq	fail

	/* --- 21: ashp  shift right 1, round-half-up: 128 -> 13 --- */
	movl	$21,r11
	cvtlp	$128,$3,p1
	ashp	$-1,$3,p1,$5,$3,p2
	cvtpl	$3,p2,r0
	cmpl	r0,$13
	jneq	fail

	/* --- 22: ashp  negative shift right, no round: -1230 -> -123 --- */
	movl	$22,r11
	cvtlp	$-1230,$4,p1
	ashp	$-1,$4,p1,$0,$4,p2
	cvtpl	$4,p2,r0
	cmpl	r0,$-123
	jneq	fail

	/* --- 23: cvtps  +123 -> leading-separate "+123" --- */
	movl	$23,r11
	cvtlp	$123,$3,p1
	cvtps	$3,p1,$3,s1
	movzbl	s1,r0
	cmpl	r0,$43			/* '+' */
	jneq	fail
	movzbl	s1+1,r0
	cmpl	r0,$49			/* '1' */
	jneq	fail
	movzbl	s1+2,r0
	cmpl	r0,$50			/* '2' */
	jneq	fail
	movzbl	s1+3,r0
	cmpl	r0,$51			/* '3' */
	jneq	fail

	/* --- 24: cvtsp  round-trip "+123" -> packed -> 123 --- */
	movl	$24,r11
	cvtsp	$3,s1,$3,p2
	cvtpl	$3,p2,r0
	cmpl	r0,$123
	jneq	fail

	/* --- 25: cvtps  -45 -> "-045" --- */
	movl	$25,r11
	cvtlp	$-45,$3,p1
	cvtps	$3,p1,$3,s2
	movzbl	s2,r0
	cmpl	r0,$45			/* '-' */
	jneq	fail
	movzbl	s2+1,r0
	cmpl	r0,$48			/* '0' */
	jneq	fail
	movzbl	s2+3,r0
	cmpl	r0,$53			/* '5' */
	jneq	fail

	/* --- 26: cvtsp  round-trip "-045" -> packed -> -45 --- */
	movl	$26,r11
	cvtsp	$3,s2,$3,p3
	cvtpl	$3,p3,r0
	cmpl	r0,$-45
	jneq	fail

	/* --- 27: editpc  MOVE 3 of +123 -> "123" --- */
	movl	$27,r11
	cvtlp	$123,$3,p1
	editpc	$3,p1,epmove,edst
	movzbl	edst,r0
	cmpl	r0,$49			/* '1' */
	jneq	fail
	movzbl	edst+1,r0
	cmpl	r0,$50			/* '2' */
	jneq	fail
	movzbl	edst+2,r0
	cmpl	r0,$51			/* '3' */
	jneq	fail

	/* --- 28: editpc  MOVE 3 of +5 (005) -> "  5" (leading fill) --- */
	movl	$28,r11
	cvtlp	$5,$3,p1
	editpc	$3,p1,epmove,edst
	movzbl	edst,r0
	cmpl	r0,$32			/* ' ' */
	jneq	fail
	movzbl	edst+1,r0
	cmpl	r0,$32			/* ' ' */
	jneq	fail
	movzbl	edst+2,r0
	cmpl	r0,$53			/* '5' */
	jneq	fail

	/* --- 29: editpc  LOAD_FILL '*', FILL 2, MOVE 3 of +123 -> "**123" --- */
	movl	$29,r11
	cvtlp	$123,$3,p1
	editpc	$3,p1,epfill,edst
	movzbl	edst,r0
	cmpl	r0,$42			/* '*' */
	jneq	fail
	movzbl	edst+1,r0
	cmpl	r0,$42			/* '*' */
	jneq	fail
	movzbl	edst+4,r0
	cmpl	r0,$51			/* '3' */
	jneq	fail

	/* --- 30: editpc  STORE_SIGN + MOVE 3 of -123 -> "-123" --- */
	movl	$30,r11
	cvtlp	$-123,$3,p1
	editpc	$3,p1,epsign,edst
	movzbl	edst,r0
	cmpl	r0,$45			/* '-' */
	jneq	fail
	movzbl	edst+1,r0
	cmpl	r0,$49			/* '1' */
	jneq	fail
	movzbl	edst+3,r0
	cmpl	r0,$51			/* '3' */
	jneq	fail

	/* all checks passed: write(1,"ok\n",3), exit(0) */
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

	/* hand-laid packed spot-check constants */
pk123:	.byte	0x12,0x3c		/* +123, len 3 */
pk5:	.byte	0x5c			/* +5, len 1 */

	/* editpc pattern byte streams */
epmove:	.byte	0x93,0x00		/* MOVE 3 ; END */
epfill:	.byte	0x40,0x2a,0x82,0x93,0x00 /* LOAD_FILL '*' ; FILL 2 ; MOVE 3 ; END */
epsign:	.byte	0x04,0x93,0x00		/* STORE_SIGN ; MOVE 3 ; END */

	/* working buffers */
p1:	.byte	0,0,0,0,0,0,0,0
p2:	.byte	0,0,0,0,0,0,0,0
p3:	.byte	0,0,0,0,0,0,0,0
s1:	.byte	0,0,0,0,0,0,0,0
s2:	.byte	0,0,0,0,0,0,0,0
edst:	.byte	0,0,0,0,0,0,0,0
