/* Long-tail instruction probe for vax11-apsim.
 *
 * Self-checking exerciser for the instructions not covered by the other test
 * probes: byte/word integer variants (mulb3, divb2/3, bisb2/3, bicb2/3, xorb2,
 * mcomw, incw, decw), extended arithmetic (emul, ashq, adawi), the FP<->byte/
 * word converts (cvtbf/cvtfb, cvtbd/cvtdb, cvtwd/cvtdw, cvtrdl), the advanced
 * FP ops (acbf/acbd, polyf/polyd, emodf/emodd), the address-of variants
 * (movaw/movaq/movad/movag, pushaw/pushal/pushaq/pushad), packed<->trailing
 * (movp, cvtpt, cvttp), crc, movtuc, and insqti.
 *
 * Every expected value is derived INDEPENDENTLY -- round-trips, algebraic
 * identities, hand-computed products/CRCs, or address equalities -- never
 * copied from apsim's own output.  r11 holds the current test id and is
 * returned as the exit code on failure so a non-"ok" run pinpoints the first
 * broken check.  String/decimal/crc ops clobber R0-R5, so saved state lives in
 * R6-R11.  All long branches to `fail` use the jump (j*) forms.  Prints "ok".
 *
 * as:  ../../bin/vax11-as -o /tmp/misc.out tests/misc.s
 * run: VAX11_UNIVERSE=netbsd ../../bin/vax11-apsim /tmp/misc.out
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* ---- build the sparse translation/CRC/poly tables at runtime ---- */
	movb	$0x33,cptbl+0x3c	/* cvtpt: (dig 3 << 4 | sign 0xC) -> '3' */
	movb	$0xc3,cttbl+0x33	/* cvttp: '3' -> digit 3, plus sign (0xC) */
	movl	$0x12345678,crctbl+60	/* crc table longword for nibble 0xF */
	movb	$0x61,mtutbl+0x41	/* movtuc: 'A' -> 'a' */
	movb	$0x62,mtutbl+0x42	/* movtuc: 'B' -> 'b' */
	movb	$0xff,mtutbl+0x43	/* movtuc: 'C' -> escape byte 0xff */
	movb	$0x64,mtutbl+0x44	/* movtuc: 'D' -> 'd' */
	movf	$0f2.0,ptblf		/* polyf coeffs: 2.0*x + 3.0 */
	movf	$0f3.0,ptblf+4
	movd	$0f1.0,ptbld		/* polyd coeffs: 1.0*x + 1.0 */
	movd	$0f1.0,ptbld+8

	/* ================= byte / word integer variants ================= */

	/* 1: mulb3  6*7 = 42 (byte, 3-operand) */
	movl	$1,r11
	clrl	r0
	mulb3	$6,$7,r0
	cmpl	r0,$42
	jneq	fail

	/* 2: divb2  100/7 = 14 (byte, dst /= src) */
	movl	$2,r11
	clrl	r0
	movb	$100,r0
	divb2	$7,r0
	cmpl	r0,$14
	jneq	fail

	/* 3: divb3  100/7 = 14 (byte, 3-operand: divisor,dividend,dst) */
	movl	$3,r11
	clrl	r0
	divb3	$7,$100,r0
	cmpl	r0,$14
	jneq	fail

	/* 4: bisb2  0x0f | 0xf0 = 0xff (byte OR) */
	movl	$4,r11
	clrl	r0
	movb	$0x0f,r0
	bisb2	$0xf0,r0
	cmpl	r0,$0xff
	jneq	fail

	/* 5: bisb3  0xf0 | 0x0f = 0xff (byte OR, 3-operand) */
	movl	$5,r11
	clrl	r0
	bisb3	$0xf0,$0x0f,r0
	cmpl	r0,$0xff
	jneq	fail

	/* 6: bicb2  0xff & ~0x0f = 0xf0 (byte AND-NOT) */
	movl	$6,r11
	clrl	r0
	movb	$0xff,r0
	bicb2	$0x0f,r0
	cmpl	r0,$0xf0
	jneq	fail

	/* 7: bicb3  0xff & ~0x0f = 0xf0 (byte AND-NOT, 3-operand) */
	movl	$7,r11
	clrl	r0
	bicb3	$0x0f,$0xff,r0
	cmpl	r0,$0xf0
	jneq	fail

	/* 8: xorb2  0xff ^ 0x0f = 0xf0 (byte XOR) */
	movl	$8,r11
	clrl	r0
	movb	$0xff,r0
	xorb2	$0x0f,r0
	cmpl	r0,$0xf0
	jneq	fail

	/* 9: mcomw  0 -> 0xffff (word ones-complement) ; N=1 */
	movl	$9,r11
	clrl	r0
	mcomw	$0,r0
	jgeq	fail			/* 0xffff as word is negative */
	cmpl	r0,$0xffff
	jneq	fail

	/* 10: incw  0x7fff -> 0x8000 (word) ; V=1 N=1 */
	movl	$10,r11
	clrl	r0
	movw	$0x7fff,r0
	incw	r0
	jvc	fail
	jgeq	fail			/* 0x8000 as word is negative */
	cmpl	r0,$0x8000
	jneq	fail

	/* 11: incw  0xffff -> 0 (word) ; C=1 Z=1 */
	movl	$11,r11
	clrl	r0
	movw	$0xffff,r0
	incw	r0
	jcc	fail
	jneq	fail			/* Z=1 */
	cmpl	r0,$0
	jneq	fail

	/* 12: decw  0 -> 0xffff (word) ; C=1(borrow) N=1 */
	movl	$12,r11
	clrl	r0
	decw	r0
	jcc	fail
	jgeq	fail
	cmpl	r0,$0xffff
	jneq	fail

	/* ================= extended arithmetic ================= */

	/* 13: emul  3*4 + 0 -> quadword 12 (r0:r1) */
	movl	$13,r11
	emul	$3,$4,$0,r0
	cmpl	r0,$12
	jneq	fail
	tstl	r1			/* high longword 0 */
	jneq	fail

	/* 14: emul  0x10000*0x10000 = 2^32 -> low 0, high 1 */
	movl	$14,r11
	emul	$0x10000,$0x10000,$0,r0
	tstl	r0
	jneq	fail
	cmpl	r1,$1
	jneq	fail

	/* 15: emul  3*4 + 5 = 17 (addend folded into product) */
	movl	$15,r11
	emul	$3,$4,$5,r0
	cmpl	r0,$17
	jneq	fail
	tstl	r1
	jneq	fail

	/* 16: emul  -1*1 = -1 -> quadword all-ones (r0=r1=-1) ; N=1 */
	movl	$16,r11
	emul	$-1,$1,$0,r0
	cmpl	r0,$-1
	jneq	fail
	cmpl	r1,$-1
	jneq	fail

	/* 17: ashq  1 << 4 = 16 (quadword left) */
	movl	$17,r11
	movl	$1,r0
	clrl	r1			/* source quad r0:r1 = 1 */
	ashq	$4,r0,r2
	cmpl	r2,$16
	jneq	fail
	tstl	r3
	jneq	fail

	/* 18: ashq  16 >> 4 = 1 (quadword right restores) */
	movl	$18,r11
	ashq	$-4,r2,r4
	cmpl	r4,$1
	jneq	fail
	tstl	r5
	jneq	fail

	/* 19: ashq  1 << 32 -> low 0, high 1 (crosses the longword boundary) */
	movl	$19,r11
	movl	$1,r0
	clrl	r1
	ashq	$32,r0,r2
	tstl	r2
	jneq	fail
	cmpl	r3,$1
	jneq	fail

	/* 20: ashq  (1<<32) >> 32 = 1 (crosses back) */
	movl	$20,r11
	ashq	$-32,r2,r4
	cmpl	r4,$1
	jneq	fail
	tstl	r5
	jneq	fail

	/* 21: adawi  100 + 23 = 123 into an aligned word in memory */
	movl	$21,r11
	movl	$100,aw
	adawi	$23,aw
	movzwl	aw,r0
	cmpl	r0,$123
	jneq	fail

	/* 22: adawi  0x7fff + 1 -> 0x8000 ; V=1 (word overflow) */
	movl	$22,r11
	movl	$0x7fff,aw
	adawi	$1,aw
	jvc	fail
	movzwl	aw,r0
	cmpl	r0,$0x8000
	jneq	fail

	/* ================= FP byte / word converts ================= */

	/* 23: cvtbf  byte 2 -> F 2.0 */
	movl	$23,r11
	cvtbf	$2,r0
	cmpf	r0,$0f2.0
	jneq	fail

	/* 24: cvtfb  F 3.0 -> byte 3 */
	movl	$24,r11
	clrl	r0
	cvtfb	$0f3.0,r0
	cmpl	r0,$3
	jneq	fail

	/* 25: cvtbf/cvtfb integer round-trip 7 */
	movl	$25,r11
	cvtbf	$7,r0
	clrl	r1
	cvtfb	r0,r1
	cmpl	r1,$7
	jneq	fail

	/* 26: cvtbd  byte 2 -> D 2.0 */
	movl	$26,r11
	cvtbd	$2,r2
	cmpd	r2,$0f2.0
	jneq	fail

	/* 27: cvtdb  D 3.0 -> byte 3 */
	movl	$27,r11
	movd	$0f3.0,r2
	clrl	r0
	cvtdb	r2,r0
	cmpl	r0,$3
	jneq	fail

	/* 28: cvtwd  word 5 -> D 5.0 */
	movl	$28,r11
	cvtwd	$5,r2
	cmpd	r2,$0f5.0
	jneq	fail

	/* 29: cvtdw  D 6.0 -> word 6 */
	movl	$29,r11
	movd	$0f6.0,r2
	clrl	r0
	cvtdw	r2,r0
	cmpl	r0,$6
	jneq	fail

	/* 30: cvtbd/cvtdb integer round-trip 9 */
	movl	$30,r11
	cvtbd	$9,r2
	clrl	r0
	cvtdb	r2,r0
	cmpl	r0,$9
	jneq	fail

	/* 31: cvtwd/cvtdw integer round-trip 11 */
	movl	$31,r11
	cvtwd	$11,r2
	clrl	r0
	cvtdw	r2,r0
	cmpl	r0,$11
	jneq	fail

	/* 32: cvtrdl  rounds D 1.5 -> long 2 */
	movl	$32,r11
	cvtrdl	$0f1.5,r0
	cmpl	r0,$2
	jneq	fail

	/* 33: cvtdl truncates 1.5 -> 1 while cvtrdl rounds -> 2 (contrast) */
	movl	$33,r11
	cvtdl	$0f1.5,r0
	cvtrdl	$0f1.5,r1
	cmpl	r0,$1
	jneq	fail
	cmpl	r1,$2
	jneq	fail

	/* ================= advanced FP: acb / poly / emod ================= */

	/* 34: acbf loop.  index 1.0, add 1.0, limit 3.0 -> 3 iterations, idx 4.0 */
	movl	$34,r11
	clrl	r6			/* iteration counter */
	movf	$0f1.0,r7
acbfl:	incl	r6
	acbf	$0f3.0,$0f1.0,r7,acbfl
	cmpl	r6,$3
	jneq	fail
	cmpf	r7,$0f4.0
	jneq	fail

	/* 35: acbd loop (D).  same shape -> 3 iterations, idx 4.0 */
	movl	$35,r11
	clrl	r6
	movd	$0f1.0,r2
acbdl:	incl	r6
	acbd	$0f3.0,$0f1.0,r2,acbdl
	cmpl	r6,$3
	jneq	fail
	cmpd	r2,$0f4.0
	jneq	fail

	/* 36: polyf  P(x)=2x+3 at x=2.0 -> 7.0 (result in r0) */
	movl	$36,r11
	polyf	$0f2.0,$1,ptblf
	cmpf	r0,$0f7.0
	jneq	fail

	/* 37: polyd  P(x)=x+1 at x=3.0 -> 4.0 (result in r0:r1) */
	movl	$37,r11
	polyd	$0f3.0,$1,ptbld
	cmpd	r0,$0f4.0
	jneq	fail

	/* 38: emodf  2.5 * 3.0 = 7.5 -> int 7 (r0), fraction 0.5 (r1) */
	movl	$38,r11
	emodf	$0f2.5,$0,$0f3.0,r0,r1
	cmpl	r0,$7
	jneq	fail
	cmpf	r1,$0f0.5
	jneq	fail

	/* 39: emodd  2.5 * 3.0 = 7.5 -> int 7 (r0), fraction 0.5 (r2:r3) */
	movl	$39,r11
	emodd	$0f2.5,$0,$0f3.0,r0,r2
	cmpl	r0,$7
	jneq	fail
	cmpd	r2,$0f0.5
	jneq	fail

	/* ================= address-of variants ================= */

	/* 40: movaw addr == movab addr */
	movl	$40,r11
	movaw	dat,r0
	movab	dat,r1
	cmpl	r0,r1
	jneq	fail

	/* 41: movaq addr == movab addr */
	movl	$41,r11
	movaq	dat,r0
	movab	dat,r1
	cmpl	r0,r1
	jneq	fail

	/* 42: movad addr == movab addr */
	movl	$42,r11
	movad	dat,r0
	movab	dat,r1
	cmpl	r0,r1
	jneq	fail

	/* 43: movag addr == movab addr */
	movl	$43,r11
	movag	dat,r0
	movab	dat,r1
	cmpl	r0,r1
	jneq	fail

	/* 44: pushaw pushes addr == movab addr */
	movl	$44,r11
	pushaw	dat
	movl	(sp)+,r0
	movab	dat,r1
	cmpl	r0,r1
	jneq	fail

	/* 45: pushal pushes addr == movab addr */
	movl	$45,r11
	pushal	dat
	movl	(sp)+,r0
	movab	dat,r1
	cmpl	r0,r1
	jneq	fail

	/* 46: pushaq pushes addr == movab addr */
	movl	$46,r11
	pushaq	dat
	movl	(sp)+,r0
	movab	dat,r1
	cmpl	r0,r1
	jneq	fail

	/* 47: pushad pushes addr == movab addr */
	movl	$47,r11
	pushad	dat
	movl	(sp)+,r0
	movab	dat,r1
	cmpl	r0,r1
	jneq	fail

	/* ================= packed <-> trailing ================= */

	/* 48: movp copies a packed number: 123 round-trips */
	movl	$48,r11
	cvtlp	$123,$3,p1
	movp	$3,p1,p2
	cvtpl	$3,p2,r0
	cmpl	r0,$123
	jneq	fail

	/* 49: movp of a negative number sets N; value -45 round-trips */
	movl	$49,r11
	cvtlp	$-45,$3,p1
	movp	$3,p1,p2
	jgeq	fail			/* N set (packed sign negative) */
	cvtpl	$3,p2,r0
	cmpl	r0,$-45
	jneq	fail

	/* 50: cvtpt  packed +123 -> trailing-numeric "123" */
	movl	$50,r11
	cvtlp	$123,$3,p1
	cvtpt	$3,p1,cptbl,$3,tt
	movzbl	tt,r0
	cmpl	r0,$0x31		/* '1' */
	jneq	fail
	movzbl	tt+1,r0
	cmpl	r0,$0x32		/* '2' */
	jneq	fail
	movzbl	tt+2,r0
	cmpl	r0,$0x33		/* '3' (via sign-overpunch table) */
	jneq	fail

	/* 51: cvttp  trailing "123" -> packed -> 123 (round-trips 50) */
	movl	$51,r11
	cvttp	$3,tt,cttbl,$3,p2
	cvtpl	$3,p2,r0
	cmpl	r0,$123
	jneq	fail

	/* ================= crc ================= */

	/* 52: crc of empty input leaves the initial CRC unchanged */
	movl	$52,r11
	crc	crctbl,$0x12345678,$0,cstream
	cmpl	r0,$0x12345678
	jneq	fail

	/* 53: crc hand-computed.  table[15]=0x12345678 (else 0), inicrc 0,
	 *     one input byte 0x0f:
	 *       crc = 0 ^ 0x0f = 0x0000000f
	 *       crc = (0x0f>>4) ^ tbl[15] = 0 ^ 0x12345678 = 0x12345678
	 *       crc = (0x12345678>>4) ^ tbl[8=0] = 0x01234567
	 */
	movl	$53,r11
	crc	crctbl,$0,$1,cstream
	cmpl	r0,$0x01234567
	jneq	fail

	/* 54: crc is deterministic -- same input twice gives the same result */
	movl	$54,r11
	crc	crctbl,$0,$1,cstream
	movl	r0,r6
	crc	crctbl,$0,$1,cstream
	cmpl	r0,r6
	jneq	fail

	/* ================= movtuc ================= */

	/* 55: movtuc translate "ABCD"; table maps C -> escape 0xff.
	 *     Copies "ab", stops before C; V=1, R0=2, R1=src+2, R3=tbl, R5=dst+2 */
	movl	$55,r11
	movtuc	$4,mutsrc,$0xff,mtutbl,$6,mutdst
	jvc	fail			/* V set: an escape byte was hit */
	cmpl	r0,$2			/* R0 = srclen - copied = 4 - 2 */
	jneq	fail
	movab	mutsrc+2,r6		/* R1 = src + copied */
	cmpl	r1,r6
	jneq	fail
	movab	mutdst+2,r6		/* R5 = dst + copied */
	cmpl	r5,r6
	jneq	fail
	movab	mtutbl,r6		/* R3 = table addr */
	cmpl	r3,r6
	jneq	fail
	movzbl	mutdst,r0		/* 'a' */
	cmpl	r0,$0x61
	jneq	fail
	movzbl	mutdst+1,r0		/* 'b' */
	cmpl	r0,$0x62
	jneq	fail
	movzbl	mutdst+2,r0		/* escape byte NOT stored -> sentinel */
	cmpl	r0,$0xee
	jneq	fail

	/* 56: movtuc translate 2 bytes "AB"; no escape -> V=0, R0=0 */
	movl	$56,r11
	movtuc	$2,mutsrc,$0xff,mtutbl,$6,mutdst2
	jvs	fail			/* V clear: no escape */
	tstl	r0			/* R0 = 0 (all consumed) */
	jneq	fail
	movzbl	mutdst2,r0		/* 'a' */
	cmpl	r0,$0x61
	jneq	fail
	movzbl	mutdst2+1,r0		/* 'b' */
	cmpl	r0,$0x62
	jneq	fail

	/* ================= insqti (interlocked queue insert at tail) ========= */

	/* The interlocked queue instructions require QUADWORD-aligned objects and
	 * take a reserved-operand fault otherwise.  Alignment cannot be arranged in
	 * the data section: this assembler downgrades .align 3 to .align 2, and the
	 * a.out it emits is OMAGIC, so the data segment starts immediately after the
	 * text with no page rounding -- the absolute address of any datum therefore
	 * moves with the text size, and a queue that happens to be aligned today
	 * silently becomes misaligned when an unrelated test above it is edited.
	 * So carve the header and both entries out of a scratch buffer at RUN time:
	 *   r9 = header, r9+8 = entry 1, r9+16 = entry 2.
	 */
	movl	$57,r11
	movab	qbuf,r9
	addl2	$7,r9
	bicl2	$7,r9

	/* 57: insqti into an empty self-relative queue.  Z set (was empty);
	 *     header forward and backward links both point at the new element. */
	clrl	(r9)			/* empty self-relative queue: both links 0 */
	clrl	4(r9)
	movab	8(r9),r10		/* entry 1 */
	insqti	(r10),(r9)
	jneq	fail			/* Z set: queue had been empty */
	movl	(r9),r0			/* hdr.fwd + hdr == first element */
	addl2	r9,r0
	cmpl	r0,r10
	jneq	fail
	movl	4(r9),r0		/* hdr.bwd + hdr == last element (== entry 1) */
	addl2	r9,r0
	cmpl	r0,r10
	jneq	fail

	/* 58: insqti a second element at the tail.  Z clear (queue non-empty);
	 *     verify the full ring hdr -> ent1 -> ent2 -> hdr. */
	movl	$58,r11
	movab	16(r9),r8		/* entry 2 */
	insqti	(r8),(r9)
	jeql	fail			/* Z clear: queue was not empty */
	movl	(r9),r0			/* hdr.fwd still -> entry 1 */
	addl2	r9,r0
	cmpl	r0,r10
	jneq	fail
	movl	4(r9),r0		/* hdr.bwd -> entry 2 (new tail) */
	addl2	r9,r0
	cmpl	r0,r8
	jneq	fail
	movl	(r10),r0		/* ent1.fwd -> ent2 */
	addl2	r10,r0
	cmpl	r0,r8
	jneq	fail
	movl	(r8),r0			/* ent2.fwd -> hdr (ring closes) */
	addl2	r8,r0
	cmpl	r0,r9
	jneq	fail

	/* ------------- all checks passed: write(1,"ok\n",3), exit(0) ---------- */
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
	.align	2
al:	.long	0,0,0,0,0
aw:	.long	0			/* aligned word target for adawi */
okmsg:	.byte	111,107,10
	.byte	0

	/* scratch for the interlocked queue: a header and two entries are carved
	 * out of this at run time, quadword aligned (see the note at test 57) */
	.align	2
qbuf:	.space	32

	/* an arbitrary label whose address the movaX/pushaX tests compute */
	.align	2
dat:	.long	0

	/* poly coefficient tables (filled at runtime by movf/movd) */
	.align	2
ptblf:	.space	8
ptbld:	.space	16

	/* crc table: 16 longwords, index by nibble (only [15] made non-zero) */
	.align	2
crctbl:	.space	64
cstream:	.byte	0x0f		/* crc input byte */

	/* packed-decimal working buffers */
p1:	.byte	0,0,0,0,0,0,0,0
p2:	.byte	0,0,0,0,0,0,0,0
tt:	.byte	0,0,0,0,0,0,0,0		/* trailing-numeric result */

	/* cvtpt / cvttp translation tables (sparse; filled at runtime) */
cptbl:	.space	256
cttbl:	.space	256

	/* movtuc source, sentinel-filled destinations, translation table */
mutsrc:	.byte	0x41,0x42,0x43,0x44	/* ABCD */
mutdst:	.byte	0xee,0xee,0xee,0xee,0xee,0xee
mutdst2:	.byte	0xee,0xee,0xee,0xee,0xee,0xee
mtutbl:	.space	256
