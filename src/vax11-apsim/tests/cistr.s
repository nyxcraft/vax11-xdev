/* CHARACTER-STRING instruction probe for vax11-apsim.
 *
 * Exercises the VAX string ops that leave results in R0-R5 AND set the
 * condition codes: movc3, movc5, cmpc3, cmpc5, locc, skpc, scanc, spanc,
 * matchc, movtc.  Every expected value below is derived by hand from the
 * VAX architecture (copy/compare/locate semantics + the completion-register
 * spec), NOT read back from the emulator.  Destination buffers are pre-filled
 * with a 0xee sentinel so an over- or under-copy is caught as a wrong byte.
 *
 * Because these ops CLOBBER R0-R5 (working + result regs), saved test state
 * lives in R6-R11: r11 = test id (returned as the exit code on failure),
 * r6 = scratch for a computed "expected address".  The instruction's own CC
 * is tested FIRST (before any cmpl/movab reshapes CC), then the R registers,
 * then the destination bytes.  Prints "ok".
 *
 * as:    ../../bin/vax11-as -o /tmp/cistr.out tests/cistr.s
 * run:   VAX11_UNIVERSE=netbsd ../../bin/vax11-apsim /tmp/cistr.out
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- build the scan/span table: digits 0x30..0x39 -> 0x01, else 0 --- */
	movb	$1,sctbl+0x30
	movb	$1,sctbl+0x31
	movb	$1,sctbl+0x32
	movb	$1,sctbl+0x33
	movb	$1,sctbl+0x34
	movb	$1,sctbl+0x35
	movb	$1,sctbl+0x36
	movb	$1,sctbl+0x37
	movb	$1,sctbl+0x38
	movb	$1,sctbl+0x39

	/* --- build the movtc table: 'A'..'D' -> 'a'..'d', else 0 --- */
	movb	$0x61,mttbl+0x41
	movb	$0x62,mttbl+0x42
	movb	$0x63,mttbl+0x43
	movb	$0x64,mttbl+0x44

	/* ================= test 1: movc3 copies 4 bytes ================= */
	movl	$1,r11
	movc3	$4,src3,dst3
	jneq	fail			/* Z must be set */
	jvs	fail			/* V clear */
	jcs	fail			/* C clear */
	tstl	r0			/* R0 = 0 */
	jneq	fail
	movab	src3+4,r6		/* R1 = src+len */
	cmpl	r1,r6
	jneq	fail
	movab	dst3+4,r6		/* R3 = dst+len */
	cmpl	r3,r6
	jneq	fail
	tstl	r5			/* R5 = 0 */
	jneq	fail
	movzbl	dst3,r0			/* dst[0] == 'A' */
	cmpl	r0,$0x41
	jneq	fail
	movzbl	dst3+3,r0		/* dst[3] == 'D' */
	cmpl	r0,$0x44
	jneq	fail
	movzbl	dst3+4,r0		/* dst[4] still sentinel (no overrun) */
	cmpl	r0,$0xee
	jneq	fail

	/* ======== test 2: movc3 overlap dst>src copies as if src read first ==== */
	/* ov = A B C D E ; copy ov[0..3] -> ov[1..4] must give A A B C D, NOT AAAAA */
	movl	$2,r11
	movc3	$4,ov,ov+1
	movzbl	ov+1,r0
	cmpl	r0,$0x41		/* A */
	jneq	fail
	movzbl	ov+2,r0
	cmpl	r0,$0x42		/* B  (a naive forward copy would give A) */
	jneq	fail
	movzbl	ov+3,r0
	cmpl	r0,$0x43		/* C */
	jneq	fail
	movzbl	ov+4,r0
	cmpl	r0,$0x44		/* D */
	jneq	fail

	/* ============= test 3: movc5 with srclen < dstlen -> fill ============= */
	/* src "123" (3) into 6-byte dst, fill '-' (0x2d) */
	movl	$3,r11
	movc5	$3,src5a,$0x2d,$6,dst5a
	jeql	fail			/* Z clear (slen != dlen) */
	jcc	fail			/* C set   (slen < dlen)  */
	tstl	r0			/* R0 = max(slen-dlen,0) = 0 */
	jneq	fail
	movab	src5a+3,r6		/* R1 = src + min(slen,dlen) = src+3 */
	cmpl	r1,r6
	jneq	fail
	movab	dst5a+6,r6		/* R3 = dst + dlen = dst+6 */
	cmpl	r3,r6
	jneq	fail
	movzbl	dst5a,r0		/* '1' */
	cmpl	r0,$0x31
	jneq	fail
	movzbl	dst5a+2,r0		/* '3' */
	cmpl	r0,$0x33
	jneq	fail
	movzbl	dst5a+3,r0		/* first fill byte '-' */
	cmpl	r0,$0x2d
	jneq	fail
	movzbl	dst5a+5,r0		/* last fill byte '-' */
	cmpl	r0,$0x2d
	jneq	fail
	movzbl	dst5a+6,r0		/* sentinel beyond dst len untouched */
	cmpl	r0,$0xee
	jneq	fail

	/* ============ test 4: movc5 with srclen > dstlen -> truncate ========== */
	/* src "ABCDE" (5) into 3-byte dst, fill '-' */
	movl	$4,r11
	movc5	$5,src5b,$0x2d,$3,dst5b
	jeql	fail			/* Z clear (slen != dlen) */
	jcs	fail			/* C clear (slen NOT < dlen) */
	cmpl	r0,$2			/* R0 = slen-dlen = 2 (residual) */
	jneq	fail
	movab	src5b+3,r6		/* R1 = src + min(slen,dlen) = src+3 */
	cmpl	r1,r6
	jneq	fail
	movab	dst5b+3,r6		/* R3 = dst + dlen = dst+3 */
	cmpl	r3,r6
	jneq	fail
	movzbl	dst5b,r0		/* 'A' */
	cmpl	r0,$0x41
	jneq	fail
	movzbl	dst5b+2,r0		/* 'C' (last copied) */
	cmpl	r0,$0x43
	jneq	fail
	movzbl	dst5b+3,r0		/* sentinel: truncated, never written */
	cmpl	r0,$0xee
	jneq	fail

	/* ================= test 5: cmpc3 equal strings ================= */
	movl	$5,r11
	cmpc3	$4,c1,c2
	jneq	fail			/* Z set (equal) */
	tstl	r0			/* R0 = len - k = 0 (all matched) */
	jneq	fail

	/* ============ test 6: cmpc3 differ, src1 < src2 ============ */
	/* "ABCD" vs "ABCE": byte 3 differs, 0x44 < 0x45 -> N set, Z clear */
	movl	$6,r11
	cmpc3	$4,c1,c3
	jeql	fail			/* Z clear (differ) */
	jgeq	fail			/* N set (src1 < src2) */
	cmpl	r0,$1			/* R0 = len - k = 4 - 3 = 1 */
	jneq	fail
	movab	c1+3,r6			/* R1 = src1 + k */
	cmpl	r1,r6
	jneq	fail

	/* ============ test 7: cmpc3 differ, src1 > src2 ============ */
	/* "ABCE" vs "ABCD": byte 3 differs, 0x45 > 0x44 -> N clear, Z clear */
	movl	$7,r11
	cmpc3	$4,c3,c1
	jeql	fail			/* Z clear (differ) */
	jlss	fail			/* N clear (src1 > src2) */
	cmpl	r0,$1			/* R0 = 1 */
	jneq	fail

	/* ===== test 8: cmpc5 with fill extension, mismatch inside fill ===== */
	/* "ABCD"(4) vs "AB"(2) filled with 'C'(0x43):
	 *   k0 A=A, k1 B=B, k2 C=fill('C'), k3 D('D')!=fill('C') -> src1>src2 */
	movl	$8,r11
	cmpc5	$4,c5a,$0x43,$2,c5b
	jeql	fail			/* Z clear (differ) */
	jlss	fail			/* N clear (0x44 > 0x43) */
	cmpl	r0,$1			/* R0 = l1 - k = 4 - 3 = 1 */
	jneq	fail
	tstl	r2			/* R2 = 0 (k >= l2) */
	jneq	fail

	/* ================= test 9: locc finds char ================= */
	/* "abczde": 'z'(0x7a) at offset 3, len 6 */
	movl	$9,r11
	locc	$0x7a,$6,locbuf
	jeql	fail			/* Z clear (found) */
	cmpl	r0,$3			/* R0 = len - k = 6 - 3 = 3 */
	jneq	fail
	movab	locbuf+3,r6		/* R1 = addr + k */
	cmpl	r1,r6
	jneq	fail

	/* ============ test 10: locc char absent ============ */
	/* search only first 3 bytes "abc": no 'z' -> Z set, R0 = 0 */
	movl	$10,r11
	locc	$0x7a,$3,locbuf
	jneq	fail			/* Z set (not found) */
	tstl	r0			/* R0 = 0 */
	jneq	fail
	movab	locbuf+3,r6		/* R1 = addr + len */
	cmpl	r1,r6
	jneq	fail

	/* ================= test 11: skpc skips leading char ================= */
	/* "   AB": three 0x20 then 'A' at offset 3, len 5 */
	movl	$11,r11
	skpc	$0x20,$5,skpbuf
	jeql	fail			/* Z clear (hit a non-matching byte) */
	cmpl	r0,$2			/* R0 = len - k = 5 - 3 = 2 */
	jneq	fail
	movab	skpbuf+3,r6		/* R1 = addr + k */
	cmpl	r1,r6
	jneq	fail

	/* ============ test 12: skpc all bytes equal -> runs off end ============ */
	movl	$12,r11
	skpc	$0x20,$3,skp2
	jneq	fail			/* Z set (k == len) */
	tstl	r0			/* R0 = 0 */
	jneq	fail

	/* ================= test 13: scanc stops at table hit ================= */
	/* "abc7de": '7'(0x37) has table entry 0x01 -> stop at offset 3 */
	movl	$13,r11
	scanc	$6,scanbuf,sctbl,$0x01
	jeql	fail			/* Z clear (found a flagged byte) */
	cmpl	r0,$3			/* R0 = len - k = 6 - 3 = 3 */
	jneq	fail
	movab	scanbuf+3,r6		/* R1 = addr + k */
	cmpl	r1,r6
	jneq	fail
	movab	sctbl,r6		/* R3 = table addr */
	cmpl	r3,r6
	jneq	fail

	/* ============ test 14: scanc no flagged byte in range ============ */
	/* first 3 bytes "abc" have zero table entries -> run off end */
	movl	$14,r11
	scanc	$3,scanbuf,sctbl,$0x01
	jneq	fail			/* Z set (k == len) */
	tstl	r0			/* R0 = 0 */
	jneq	fail

	/* ================= test 15: spanc stops at first non-member ========= */
	/* "789xy": 7,8,9 flagged (span continues), 'x' unflagged -> stop at 3 */
	movl	$15,r11
	spanc	$5,spanbuf,sctbl,$0x01
	jeql	fail			/* Z clear (hit a non-member) */
	cmpl	r0,$2			/* R0 = len - k = 5 - 3 = 2 */
	jneq	fail
	movab	spanbuf+3,r6		/* R1 = addr + k */
	cmpl	r1,r6
	jneq	fail

	/* ================= test 16: matchc finds substring ================= */
	/* object "CDE" inside source "ABCDEFG" at offset 2 */
	movl	$16,r11
	matchc	$3,matchobj,$7,matchsrc
	jneq	fail			/* Z set (found) */
	tstl	r0			/* R0 = 0 */
	jneq	fail
	movab	matchobj+3,r6		/* R1 = obj + objlen */
	cmpl	r1,r6
	jneq	fail
	cmpl	r2,$2			/* R2 = srclen - (ii+objlen) = 7-5 = 2 */
	jneq	fail
	movab	matchsrc+5,r6		/* R3 = src + ii + objlen = src+5 */
	cmpl	r3,r6
	jneq	fail

	/* ============ test 17: matchc substring absent ============ */
	/* object "XYZ" not in "ABCDEFG" */
	movl	$17,r11
	matchc	$3,matchobj2,$7,matchsrc
	jeql	fail			/* Z clear (not found) */
	cmpl	r0,$3			/* R0 = objlen = 3 */
	jneq	fail
	movab	matchobj2,r6		/* R1 = obj (unchanged) */
	cmpl	r1,r6
	jneq	fail
	movab	matchsrc+7,r6		/* R3 = src + srclen */
	cmpl	r3,r6
	jneq	fail

	/* ============ test 18: movtc translate, srclen == dstlen ============ */
	/* "ABCD" through table -> "abcd" */
	movl	$18,r11
	movtc	$4,mtsrc,$0x2a,mttbl,$4,mtdst
	jneq	fail			/* Z set (slen == dlen) */
	jcs	fail			/* C clear (NOT slen < dlen) */
	tstl	r0			/* R0 = 0 */
	jneq	fail
	movab	mttbl,r6		/* R3 = table addr */
	cmpl	r3,r6
	jneq	fail
	movab	mtdst+4,r6		/* R5 = dst + dlen */
	cmpl	r5,r6
	jneq	fail
	movzbl	mtdst,r0		/* 'a' */
	cmpl	r0,$0x61
	jneq	fail
	movzbl	mtdst+3,r0		/* 'd' */
	cmpl	r0,$0x64
	jneq	fail
	movzbl	mtdst+4,r0		/* sentinel untouched */
	cmpl	r0,$0xee
	jneq	fail

	/* ============ test 19: movtc translate + fill, dstlen > srclen ======== */
	/* first 2 of "ABCD" -> "ab", then fill 2 bytes with '*'(0x2a) */
	movl	$19,r11
	movtc	$2,mtsrc,$0x2a,mttbl,$4,mtdst2
	jeql	fail			/* Z clear (slen != dlen) */
	jcc	fail			/* C set (slen < dlen) */
	movzbl	mtdst2,r0		/* 'a' */
	cmpl	r0,$0x61
	jneq	fail
	movzbl	mtdst2+1,r0		/* 'b' */
	cmpl	r0,$0x62
	jneq	fail
	movzbl	mtdst2+2,r0		/* fill '*' */
	cmpl	r0,$0x2a
	jneq	fail
	movzbl	mtdst2+3,r0		/* fill '*' */
	cmpl	r0,$0x2a
	jneq	fail

	/* ====== test 20: movtuc stops on the DESTINATION running out ========= *
	 * "ABCD" (srclen 4) through the table into a 2-byte destination.  Two
	 * bytes translate ("ab"), then the destination is full.  Per the VAX:
	 *   R0 = untranslated source remaining = 2      R1 = src + 2
	 *   R4 = unfilled destination remaining = 0     R5 = dst + 2
	 *   N/Z/C are a CMPW of the ORIGINAL srclen vs dstlen (4 vs 2):
	 *     N=0 (not 4 LSS 2), Z=0 (not equal), C=0 (not 4 LSSU 2)
	 *   V = 0 (stopped by length, not by the escape byte)
	 * apsim used to force R4=0 and report Z from R0 and N/C as 0.
	 */
	movl	$20,r11
	movtuc	$4,mtsrc,$0x2a,mttbl,$2,mtudst
	jvs	fail			/* V clear: no escape match */
	jlss	fail			/* N clear: 4 not LSS 2 */
	jeql	fail			/* Z clear: 4 != 2 */
	jcs	fail			/* C clear: 4 not LSSU 2 */
	cmpl	r0,$2
	jneq	fail			/* source remaining */
	tstl	r4
	jneq	fail			/* destination remaining = 0 */
	cmpb	mtudst,$0x61		/* 'a' */
	jneq	fail
	cmpb	mtudst+1,$0x62		/* 'b' */
	jneq	fail
	cmpb	mtudst+2,$0xee		/* untouched sentinel */
	jneq	fail

	/* ====== test 21: movtuc with dstlen > srclen leaves R4 nonzero ======= *
	 * srclen 2, dstlen 4: the SOURCE runs out first, so R0=0 and R4=2 --
	 * the case that exposed the hard-wired R4.  N/Z/C compare 2 vs 4:
	 * N=1 (2 LSS 4), Z=0, C=1 (2 LSSU 4).
	 */
	movl	$21,r11
	movtuc	$2,mtsrc,$0x2a,mttbl,$4,mtudst2
	jvs	fail			/* V clear */
	jgeq	fail			/* N SET: 2 LSS 4 */
	jeql	fail			/* Z clear */
	jcc	fail			/* C SET: 2 LSSU 4 */
	tstl	r0
	jneq	fail			/* source exhausted */
	cmpl	r4,$2
	jneq	fail			/* destination remaining = 2 */

	/* ====== test 22: movtuc stops on the ESCAPE byte, setting V ========== *
	 * Translate "ABCD" with the escape set to 'c' (the translation of 'C').
	 * Two bytes are stored, then the translated 'c' matches the escape: it is
	 * NOT stored, R1 points AT the offending source byte, and V is set.
	 */
	movl	$22,r11
	movtuc	$4,mtsrc,$0x63,mttbl,$4,mtudst3
	jvc	fail			/* V SET: terminated by the escape */
	cmpl	r0,$2			/* 'C','D' left untranslated */
	jneq	fail
	cmpl	r4,$2			/* two destination bytes unfilled */
	jneq	fail
	cmpb	mtudst3+2,$0xee		/* the escaping byte was not stored */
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
al:	.long	0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0

	/* movc3 basic */
src3:	.byte	0x41,0x42,0x43,0x44		/* ABCD */
dst3:	.byte	0xee,0xee,0xee,0xee,0xee,0xee

	/* movc3 overlap */
ov:	.byte	0x41,0x42,0x43,0x44,0x45,0xee,0xee	/* ABCDE */

	/* movc5 fill */
src5a:	.byte	0x31,0x32,0x33			/* 123 */
dst5a:	.byte	0xee,0xee,0xee,0xee,0xee,0xee,0xee,0xee

	/* movc5 truncate */
src5b:	.byte	0x41,0x42,0x43,0x44,0x45		/* ABCDE */
dst5b:	.byte	0xee,0xee,0xee,0xee,0xee

	/* cmpc3 */
c1:	.byte	0x41,0x42,0x43,0x44		/* ABCD */
c2:	.byte	0x41,0x42,0x43,0x44		/* ABCD (equal to c1) */
c3:	.byte	0x41,0x42,0x43,0x45		/* ABCE */

	/* cmpc5 */
c5a:	.byte	0x41,0x42,0x43,0x44		/* ABCD */
c5b:	.byte	0x41,0x42			/* AB */

	/* locc */
locbuf:	.byte	0x61,0x62,0x63,0x7a,0x64,0x65	/* abczde */

	/* skpc */
skpbuf:	.byte	0x20,0x20,0x20,0x41,0x42		/* "   AB" */
skp2:	.byte	0x20,0x20,0x20			/* "   " */

	/* scanc / spanc */
scanbuf:	.byte	0x61,0x62,0x63,0x37,0x64,0x65	/* abc7de */
spanbuf:	.byte	0x37,0x38,0x39,0x78,0x79	/* 789xy */
sctbl:	.space	256

	/* matchc */
matchsrc:	.byte	0x41,0x42,0x43,0x44,0x45,0x46,0x47	/* ABCDEFG */
matchobj:	.byte	0x43,0x44,0x45			/* CDE */
matchobj2:	.byte	0x58,0x59,0x5a			/* XYZ */

	/* movtc */
mtsrc:	.byte	0x41,0x42,0x43,0x44		/* ABCD */
mtdst:	.byte	0xee,0xee,0xee,0xee,0xee,0xee
mtdst2:	.byte	0xee,0xee,0xee,0xee,0xee,0xee

	/* movtuc (sentinel-filled so an over-copy shows up as a wrong byte) */
mtudst:	.byte	0xee,0xee,0xee,0xee,0xee,0xee
mtudst2: .byte	0xee,0xee,0xee,0xee,0xee,0xee
mtudst3: .byte	0xee,0xee,0xee,0xee,0xee,0xee

mttbl:	.space	256
