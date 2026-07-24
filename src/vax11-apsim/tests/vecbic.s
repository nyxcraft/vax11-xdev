/* Vector bic / sll decode regression probe.
 *
 * vvbicl/vsbicl (0xcc/0xcd) and vvslll/vsslll (0xe4/0xe5) are longword-only,
 * but the emulator derived the data type as (byte>>1)&3, which reads F for
 * these four (bit 2 is the bis-vs-bic / srl-vs-sll selector, not a type bit).
 * That dropped them into the float-divide path.  This pins the fix: each is a
 * real longword result read back element-by-element.  Control word nibbles are
 * <11:8>Va <7:4>Vb <3:0>Vc; bic computes Vc = Vb AND NOT Va (or NOT scalar);
 * sll computes Vc = Va << (Vb & 31) (or scalar << (Vb & 31)).  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	mtvp	$0,$4			/* vector length = 4 */

	/* vvbicl: V3 = V2 & ~V1 = vff & ~va = f0,cc,f3,fe */
	movl	$1,r11
	vldl	$0x1,va,$4		/* V1 = va  */
	vldl	$0x2,vff,$4		/* V2 = vff */
	vvbicl	$0x123			/* V3 = V2 & ~V1 */
	vstl	$0x3,vr,$4
	cmpl	vr,$0xf0
	jneq	fail
	cmpl	vr+4,$0xcc
	jneq	fail
	cmpl	vr+8,$0xf3
	jneq	fail
	cmpl	vr+12,$0xfe
	jneq	fail

	/* vsbicl: V3 = V2 & ~0x0f = ff & ~0f = f0 (all four) */
	movl	$2,r11
	vsbicl	$0x23,$0x0f		/* Vb=2(vff), Vc=3, scalar 0x0f */
	vstl	$0x3,vr,$4
	cmpl	vr,$0xf0
	jneq	fail
	cmpl	vr+12,$0xf0
	jneq	fail

	/* vvslll: V3 = V1 << (V2 & 31) = va << vsh = f0,3300,c000,10 */
	movl	$3,r11
	vldl	$0x1,va,$4		/* V1 = va  */
	vldl	$0x2,vsh,$4		/* V2 = vsh (shift counts 4,8,12,4) */
	vvslll	$0x123			/* V3 = V1 << V2 */
	vstl	$0x3,vr,$4
	cmpl	vr,$0xf0
	jneq	fail
	cmpl	vr+4,$0x3300
	jneq	fail
	cmpl	vr+8,$0xc000
	jneq	fail
	cmpl	vr+12,$0x10
	jneq	fail

	/* vsslll: V3 = 1 << (V2 & 31) = 1 << vsh = 10,100,1000,10 */
	movl	$4,r11
	vsslll	$0x23,$1		/* Vb=2(vsh), Vc=3, scalar 1 */
	vstl	$0x3,vr,$4
	cmpl	vr,$0x10
	jneq	fail
	cmpl	vr+4,$0x100
	jneq	fail
	cmpl	vr+8,$0x1000
	jneq	fail
	cmpl	vr+12,$0x10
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
va:	.long	0x0f,0x33,0x0c,0x01
vff:	.long	0xff,0xff,0xff,0xff
vsh:	.long	4,8,12,4
vr:	.long	0,0,0,0
