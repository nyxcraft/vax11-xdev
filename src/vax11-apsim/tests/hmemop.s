/* H_floating memory-operand load regression.
 *
 * decode_opnd's plain-memory read path (displacement/deferred/etc. modes)
 * loaded only the first longword, and a second only for 8-byte types -- so an
 * H_floating (16-byte) memory operand was truncated to its low longword, with
 * val2/val3/val4 left zero.  The register, immediate, and indexed paths always
 * loaded the full width, so register H operands worked and this stayed latent.
 *
 * cmph compares two H operands by unpacking their full 128-bit significands, so
 * two in-memory H values that differ ONLY in an upper longword must compare
 * UNEQUAL -- unless that longword was dropped on load, in which case they read
 * as identical.  We check each of the three upper longwords (val2/val3/val4)
 * independently, plus an all-equal control.  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* control: two identical H values (incl. nonzero low words) -> equal */
	movl	$1,r11
	cmph	heq1,heq2
	jneq	fail

	/* differ ONLY in the 2nd longword (val2) -> must be unequal */
	movl	$2,r11
	cmph	hd2a,hd2b
	jeql	fail

	/* differ ONLY in the 3rd longword (val3) -> must be unequal */
	movl	$3,r11
	cmph	hd3a,hd3b
	jeql	fail

	/* differ ONLY in the 4th longword (val4) -> must be unequal */
	movl	$4,r11
	cmph	hd4a,hd4b
	jeql	fail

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
	/* H values: word0 0x4001 = biased exp 16385 (a normal number), the rest
	   is fraction.  Same v0 throughout so only the tested longword differs. */
heq1:	.long	0x00004001,0x11111111,0x22222222,0x33333333
heq2:	.long	0x00004001,0x11111111,0x22222222,0x33333333
hd2a:	.long	0x00004001,0x11111111,0,0
hd2b:	.long	0x00004001,0xaaaaaaaa,0,0
hd3a:	.long	0x00004001,0,0x11111111,0
hd3b:	.long	0x00004001,0,0xaaaaaaaa,0
hd4a:	.long	0x00004001,0,0,0x11111111
hd4b:	.long	0x00004001,0,0,0xaaaaaaaa
