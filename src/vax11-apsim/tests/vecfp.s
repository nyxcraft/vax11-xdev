/* The vector unit's FLOATING data types, and the quadword memory forms.
 *
 * tests/vec.s covers the longword side: the control word, VLR/VMR/VCR, the
 * mask, iota, merge, gather/scatter and the integer/logical operations.  So the
 * machinery was exercised but the F, G and D paths through it never were --
 * tests/opcov.sh listed 36 vector opcodes as unreached, and all but two of them
 * are the floating arithmetic and compares plus the quadword load/store/
 * gather/scatter that feed them.  They share one loop with the longword forms
 * and differ only in vec_unpack/vec_pack, which is exactly the kind of "surely
 * it's the same code" that hides a data-type-selector bug: the byte->dt decode
 * is (byte>>1)&3, and getting it wrong is what once dropped vbic and vsll into
 * the float-divide branch (see vec.s's closing note).
 *
 *   F:  1 vvaddf/vvsubf   2 vvmulf/vvdivf   3 the vs* forms   4 vvcmpf/vscmpf
 *   G:  5 vvaddg/vvsubg   6 vvmulg/vvdivg   7 the vs* forms   8 vvcmpg/vscmpg
 *   D:  9 vvaddd/vvsubd  10 vvmuld/vvdivd  11 the vs* forms  12 vvcmpd/vscmpd
 *  13 vgathq/vscatq      14 vsync          15 vvcvt   16 divide by zero
 *
 * How each result is established, without ever trusting what apsim printed:
 *
 *  - ARITHMETIC by inverse pair: (V1+V2)-V2 must equal V1 element for element,
 *    and (V1*V2)/V2 likewise, compared against the ORIGINAL array still in
 *    memory.  Every value here is a small power-of-two-ish float that these
 *    formats represent exactly, so the round trip is exact and an inexact
 *    result is a failure, not a rounding artifact.  Each pair also carries one
 *    absolute anchor -- element 0 of the sum, checked against a constant --
 *    so a pair of mirror-image errors in add and sub cannot cancel out.
 *
 *  - THE SCALAR FORMS against the vector-vector forms with a BROADCAST vector.
 *    That is the architectural definition of a vector-scalar operation, so it
 *    is a derivation and not a tautology: vsaddf(s,Vb) must equal vvaddf(Va,Vb)
 *    when every element of Va is s.  It also pins operand ORDER for the
 *    non-commutative pair -- vssub is scalar-Vb and vsdiv is scalar/Vb, which
 *    is easy to get backwards and invisible in a commutative test.
 *
 *  - COMPARES by the bit pattern they must leave in VMR, read back with mfvp.
 *
 *  - GATHER/SCATTER by reversing an array: indices {24,16,8,0} gather a
 *    four-element quadword array backwards, and scattering that through the
 *    same indices must restore the original order.
 *
 * Emulator model (apsim_core.c vec_dispatch), as vec.s documents it:
 *   control word <15>MOE <14>MTF <11:8>Va <7:4>Vb <3:0>Vc; for a COMPARE the
 *   low nibble is the relation instead: 1 GTR 2 EQL 3 GEQ 4 LSS 5 NEQ 6 LEQ.
 *   MOE=0 throughout here, so the mask is ignored and every element is written.
 *   VV: Vc = Va op Vb.   VS: Vc = scalar op Vb.
 *   vldl/vstl cw,base,stride move longwords; vldq/vstq quadwords.
 *   vgathq cw,base: Vc[i] = mem[base+Vb[i]]; vscatq: mem[base+Vb[i]] = Vc[i].
 *   mtvp/mfvp regnum: 0=VLR 1=VMRlo 2=VMRhi 3=VCR.
 *
 * r11 holds the check id; on failure it becomes the exit code.  Prints exactly
 * "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	mtvp	$0,$4			/* VLR = 4 elements */
	mtvp	$1,$0			/* VMR = 0 (MOE is 0 anyway) */
	mtvp	$2,$0

	/* ---------------- F_floating (32-bit elements) ---------------- */

	movf	$0f1.0,fa
	movf	$0f2.0,fa+4
	movf	$0f3.0,fa+8
	movf	$0f4.0,fa+12
	movf	$0f2.0,fb		/* the broadcast vector, and the scalar */
	movf	$0f2.0,fb+4
	movf	$0f2.0,fb+8
	movf	$0f2.0,fb+12
	movf	$0f3.0,anchor		/* 1.0 + 2.0 */

	vldl	$0x1,fa,$4		/* V1 = fa */
	vldl	$0x2,fb,$4		/* V2 = fb (all 2.0) */

	/* --- 1: vvaddf then vvsubf returns the original --- */
	movl	$1,r11
	vvaddf	$0x123			/* V3 = V1 + V2 */
	vstl	$0x3,fr,$4
	cmpl	fr,anchor		/* 1.0 + 2.0 == 3.0 exactly */
	jneq	fail
	vvsubf	$0x324			/* V4 = V3 - V2 */
	vstl	$0x4,fr,$4
	movab	fr,r6
	movab	fa,r7
	movl	$4,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* --- 2: vvmulf then vvdivf returns the original --- */
	movl	$2,r11
	vvmulf	$0x123			/* V3 = V1 * V2 */
	vvdivf	$0x324			/* V4 = V3 / V2 */
	vstl	$0x4,fr,$4
	movab	fr,r6
	movab	fa,r7
	movl	$4,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* --- 3: each vs* form equals its vv* form over a broadcast vector.
	 * V2 is all 2.0, so vsXXXf(2.0, V1) must equal vvXXXf(V2, V1). --- */
	movl	$3,r11
	vvaddf	$0x213			/* V3 = V2 + V1 */
	vstl	$0x3,fr,$4
	vsaddf	$0x014,fb		/* V4 = 2.0 + V1 */
	vstl	$0x4,fs,$4
	jsb	cmp4
	vvsubf	$0x213			/* V3 = V2 - V1  (order matters) */
	vstl	$0x3,fr,$4
	vssubf	$0x014,fb		/* V4 = 2.0 - V1 */
	vstl	$0x4,fs,$4
	jsb	cmp4
	vvmulf	$0x213
	vstl	$0x3,fr,$4
	vsmulf	$0x014,fb
	vstl	$0x4,fs,$4
	jsb	cmp4
	vvdivf	$0x213			/* V3 = V2 / V1  (order matters) */
	vstl	$0x3,fr,$4
	vsdivf	$0x014,fb		/* V4 = 2.0 / V1 */
	vstl	$0x4,fs,$4
	jsb	cmp4

	/* --- 4: vvcmpf/vscmpf leave the relation in VMR.  V1={1,2,3,4} and
	 * V2 is all 2.0, so V1 LSS V2 holds for element 0 only. --- */
	movl	$4,r11
	mtvp	$1,$0
	vvcmpf	$0x124			/* Va=V1 Vb=V2 fn=4 (LSS) */
	mfvp	$1,r0
	cmpl	r0,$1			/* bit 0 only */
	jneq	fail
	mtvp	$1,$0
	vscmpf	$0x014,fb		/* Vb=V1: 2.0 LSS {1,2,3,4} holds for the
					 * last two elements */
	mfvp	$1,r0
	cmpl	r0,$12			/* bits 2 and 3 */
	jneq	fail

	/* ---------------- G_floating (64-bit elements) ---------------- */

	movg	$0g1.0,ga
	movg	$0g2.0,ga+8
	movg	$0g3.0,ga+16
	movg	$0g4.0,ga+24
	movg	$0g2.0,gb
	movg	$0g2.0,gb+8
	movg	$0g2.0,gb+16
	movg	$0g2.0,gb+24
	movg	$0g3.0,ganchor

	vldq	$0x1,ga,$8		/* V1 = ga (quadword stride) */
	vldq	$0x2,gb,$8

	/* --- 5: vvaddg / vvsubg, and the vldq/vstq round trip with them --- */
	movl	$5,r11
	vvaddg	$0x123
	vstq	$0x3,gr,$8
	cmpl	gr,ganchor
	jneq	fail
	cmpl	gr+4,ganchor+4
	jneq	fail
	vvsubg	$0x324
	vstq	$0x4,gr,$8
	movab	gr,r6
	movab	ga,r7
	movl	$8,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* --- 6: vvmulg / vvdivg --- */
	movl	$6,r11
	vvmulg	$0x123
	vvdivg	$0x324
	vstq	$0x4,gr,$8
	movab	gr,r6
	movab	ga,r7
	movl	$8,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* --- 7: the G vs* forms against the broadcast vector --- */
	movl	$7,r11
	vvaddg	$0x213
	vstq	$0x3,gr,$8
	vsaddg	$0x014,gb
	vstq	$0x4,gs,$8
	jsb	cmp8
	vvsubg	$0x213
	vstq	$0x3,gr,$8
	vssubg	$0x014,gb
	vstq	$0x4,gs,$8
	jsb	cmp8
	vvmulg	$0x213
	vstq	$0x3,gr,$8
	vsmulg	$0x014,gb
	vstq	$0x4,gs,$8
	jsb	cmp8
	vvdivg	$0x213
	vstq	$0x3,gr,$8
	vsdivg	$0x014,gb
	vstq	$0x4,gs,$8
	jsb	cmp8

	/* --- 8: vvcmpg / vscmpg --- */
	movl	$8,r11
	mtvp	$1,$0
	vvcmpg	$0x124
	mfvp	$1,r0
	cmpl	r0,$1
	jneq	fail
	mtvp	$1,$0
	vscmpg	$0x014,gb
	mfvp	$1,r0
	cmpl	r0,$12
	jneq	fail

	/* ---------------- D_floating (64-bit elements) ---------------- */

	movd	$0f1.0,da
	movd	$0f2.0,da+8
	movd	$0f3.0,da+16
	movd	$0f4.0,da+24
	movd	$0f2.0,db
	movd	$0f2.0,db+8
	movd	$0f2.0,db+16
	movd	$0f2.0,db+24
	movd	$0f3.0,danchor

	vldq	$0x1,da,$8
	vldq	$0x2,db,$8

	/* --- 9: vvaddd / vvsubd --- */
	movl	$9,r11
	vvaddd	$0x123
	vstq	$0x3,dr,$8
	cmpl	dr,danchor
	jneq	fail
	cmpl	dr+4,danchor+4
	jneq	fail
	vvsubd	$0x324
	vstq	$0x4,dr,$8
	movab	dr,r6
	movab	da,r7
	movl	$8,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* --- 10: vvmuld / vvdivd --- */
	movl	$10,r11
	vvmuld	$0x123
	vvdivd	$0x324
	vstq	$0x4,dr,$8
	movab	dr,r6
	movab	da,r7
	movl	$8,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* --- 11: the D vs* forms against the broadcast vector --- */
	movl	$11,r11
	vvaddd	$0x213
	vstq	$0x3,gr,$8
	vsaddd	$0x014,db
	vstq	$0x4,gs,$8
	jsb	cmp8
	vvsubd	$0x213
	vstq	$0x3,gr,$8
	vssubd	$0x014,db
	vstq	$0x4,gs,$8
	jsb	cmp8
	vvmuld	$0x213
	vstq	$0x3,gr,$8
	vsmuld	$0x014,db
	vstq	$0x4,gs,$8
	jsb	cmp8
	vvdivd	$0x213
	vstq	$0x3,gr,$8
	vsdivd	$0x014,db
	vstq	$0x4,gs,$8
	jsb	cmp8

	/* --- 12: vvcmpd / vscmpd --- */
	movl	$12,r11
	mtvp	$1,$0
	vvcmpd	$0x124
	mfvp	$1,r0
	cmpl	r0,$1
	jneq	fail
	mtvp	$1,$0
	vscmpd	$0x014,db
	mfvp	$1,r0
	cmpl	r0,$12
	jneq	fail

	/* --- 13: vgathq gathers a quadword array backwards, and vscatq through
	 * the same index vector puts it back in order.  V2 holds the byte
	 * offsets {24,16,8,0}; only its low longword is used as an index. --- */
	movl	$13,r11
	movl	$24,idx
	clrl	idx+4
	movl	$16,idx+8
	clrl	idx+12
	movl	$8,idx+16
	clrl	idx+20
	clrl	idx+24
	clrl	idx+28
	vldq	$0x2,idx,$8		/* V2 = the index vector */
	vgathq	$0x023,da		/* V3[i] = da[3-i] */
	vstq	$0x3,dr,$8
	movab	dr,r6			/* reversed: dr[i] must equal da[3-i] */
	movab	da+24,r7
	movl	$4,r9
2:	cmpl	(r6),(r7)
	jneq	fail
	cmpl	4(r6),4(r7)
	jneq	fail
	addl2	$8,r6
	subl2	$8,r7
	sobgtr	r9,2b
	vscatq	$0x023,ds		/* scatter it back through the same indices */
	movab	ds,r6
	movab	da,r7
	movl	$8,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* --- 14: vsync is a no-op in an in-order single-threaded simulator, but
	 * it must EXECUTE -- not fault, and not disturb the vector state. --- */
	movl	$14,r11
	vsync	$0
	mfvp	$0,r0
	cmpl	r0,$4			/* VLR still 4 */
	jneq	fail
	vstq	$0x2,ds,$8		/* V2 still holds the index vector */
	cmpl	ds,$24
	jneq	fail

	/* --- 15: vvcvt converts element-wise.  A unary operation, so the
	 * control word's Va nibble carries the convert FUNCTION rather than a
	 * source register (an apsim convention -- see apsim_core.c).
	 *
	 * Verified by round trip and by an independently-built reference, never
	 * against what apsim produced: F->D->F must return the original F
	 * vector, and L->F of {1,2,3,4} must equal the F vector already in
	 * memory, which was built with movf from short literals. --- */
	movl	$15,r11
	vldl	$0x1,fa,$4		/* V1 = {1.0,2.0,3.0,4.0} in F */
	vvcvt	$0x112			/* fn 1: F->D, V2 = (D)V1 */
	vvcvt	$0x323			/* fn 3: D->F, V3 = (F)V2 */
	vstl	$0x3,fr,$4
	movab	fr,r6
	movab	fa,r7
	movl	$4,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	movl	$1,ia			/* the same values as longwords */
	movl	$2,ia+4
	movl	$3,ia+8
	movl	$4,ia+12
	vldl	$0x4,ia,$4		/* V4 = {1,2,3,4} */
	vvcvt	$0x845			/* fn 8: L->F, V5 = (F)V4 */
	vstl	$0x5,fr,$4
	movab	fr,r6
	movab	fa,r7
	movl	$4,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	vvcvt	$0x556			/* fn 5: F->L truncating, V6 = (L)V5 */
	vstl	$0x6,fr,$4
	movab	fr,r6
	movab	ia,r7
	movl	$4,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* an unrecognized function code writes nothing: V6 survives it */
	vvcvt	$0xf56
	vstl	$0x6,fr,$4
	movab	fr,r6
	movab	ia,r7
	movl	$4,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b

	/* --- 16: a vector divide by zero POISONS the element rather than
	 * faulting.  VAX vector exceptions are recorded in vector state and
	 * delivered asynchronously, not as a fault on the scalar instruction
	 * that issued the operation, and apsim does not model that state (see
	 * docs/deferred-work.md 2.1) -- so what matters is that the element is
	 * not left holding a plausible NUMBER.  It holds sign=1,exp=0, the VAX
	 * reserved-operand encoding, which is the one bit pattern every scalar
	 * floating instruction refuses: the moment ordinary code reads this
	 * element it takes a reserved-operand fault (tests/fpexc.s covers that
	 * half).  The failure is loud at the point of use rather than silent. */
	movl	$16,r11
	clrl	fz
	clrl	fz+4
	clrl	fz+8
	clrl	fz+12
	vldl	$0x1,fa,$4		/* V1 = {1.0,2.0,3.0,4.0} */
	vldl	$0x2,fz,$4		/* V2 = all +0.0 */
	vvdivf	$0x123			/* V3 = V1 / 0 */
	vstl	$0x3,fr,$4
	movab	fr,r6
	movl	$4,r8
1:	cmpl	(r6)+,$0x00008000	/* every element, not just the first */
	jneq	fail
	sobgtr	r8,1b

	pushl	$3			/* write(1,"ok\n",3) */
	pushab	okmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* compare the two 4-longword result buffers; falls through to fail */
cmp4:	movab	fr,r6
	movab	fs,r7
	movl	$4,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b
	rsb

	/* compare the two 8-longword result buffers */
cmp8:	movab	gr,r6
	movab	gs,r7
	movl	$8,r8
1:	cmpl	(r6)+,(r7)+
	jneq	fail
	sobgtr	r8,1b
	rsb

	.data
al:	.long	0,0,0,0,0
anchor:	.long	0
ganchor: .long	0,0
danchor: .long	0,0
fa:	.long	0,0,0,0
fb:	.long	0,0,0,0
fr:	.long	0,0,0,0
fs:	.long	0,0,0,0
ga:	.long	0,0,0,0,0,0,0,0
gb:	.long	0,0,0,0,0,0,0,0
gr:	.long	0,0,0,0,0,0,0,0
gs:	.long	0,0,0,0,0,0,0,0
da:	.long	0,0,0,0,0,0,0,0
db:	.long	0,0,0,0,0,0,0,0
dr:	.long	0,0,0,0,0,0,0,0
ds:	.long	0,0,0,0,0,0,0,0
idx:	.long	0,0,0,0,0,0,0,0
ia:	.long	0,0,0,0
fz:	.long	0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
