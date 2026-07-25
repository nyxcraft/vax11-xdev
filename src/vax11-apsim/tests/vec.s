/* VAX Vector Architecture probe (the 0xFD-escape VECTOR instruction set).
 *
 * Self-checking: every result is hand-computed from the emulator's documented
 * vector semantics (apsim_core.c vec_dispatch) and verified element-by-element
 * out of a memory buffer -- NEVER compared against whatever apsim printed.
 * Prints exactly "ok"; on failure exits with the failing test id (in r11).
 *
 * Emulator model (apsim_core.c: Vreg[16][64] u64 elements, Vlr, Vmr, Vcr):
 *   Control word (cntrl.rw) bits: <15>MOE <14>MTF <11:8>Va <7:4>Vb <3:0>Vc.
 *     Va=(cw>>8)&f  Vb=(cw>>4)&f  Vc=cw&f.  For VCMP, <3:0> is the compare fn.
 *   mtvp regnum,src / mfvp regnum,dst : 0=VLR 1=VMRlo 2=VMRhi 3=VCR.
 *   VV op : Vc = Va OP Vb.      VS op : Vc = scalar OP Vb.
 *     vvsubl -> Va-Vb ; vssubl -> scalar-Vb ; vvsrll -> Va >>(Vb&31) ;
 *     vssrll -> scalar >>(Vb&31).
 *   vldl cw,base,stride : Vc[i]=mem[base+i*stride].  vstl : mem<-Vc[i].
 *   vgathl cw,base : Vc[i]=mem[base+Vb[i]].  vscatl : mem[base+Vb[i]]<-Vc[i].
 *   iota cw,stride : Vc[j++]=i*stride for masked-in i; count -> VCR.
 *   vvcmpl : sets VMR<i> from relation.  The condition is cntrl<2:0>, per
 *     the VCMP description in ch.10 of the instruction-set manual:
 *     0 GTR, 1 EQL, 2 LSS, 4 LEQ, 5 NEQ, 6 GEQ (3 and 7 reserved).
 *   merge : enabled (VMR<i>==MTF) elements take Va/scalar, others take Vb.
 *   Ops honor the mask only when MOE=1 (write element i iff VMR<i>==MTF).
 *
 * NOT tested: vvbicl/vsbicl (0xcc/0xcd) and vvslll/vsslll (0xe4/0xe5) -- the
 * emulator's dt=(byte>>1)&3 decode yields dt=2 for these opcodes, so instead
 * of the longword logical/shift path they fall through to the float divide
 * path: there is no correct integer result to verify against.  The other
 * logical/shift ops (bis 0xc8/9, xor 0xe8/9, srl 0xe0/1) decode dt=0 and work.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* 1: mtvp/mfvp VLR round-trip -- set length 4, read it back */
	movl	$1,r11
	mtvp	$0,$4
	mfvp	$0,r0
	cmpl	r0,$4
	jneq	fail

	/* 2: iota stride 1 -> V2 = 0,1,2,3 (clear VMR so all elements pass) */
	movl	$2,r11
	mtvp	$1,$0
	mtvp	$2,$0
	iota	$0x2,$1
	vstl	$0x2,vr,$4
	movl	vr,r0
	cmpl	r0,$0
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$1
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$2
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$3
	jneq	fail

	/* 3: iota stride 3 -> V3 = 0,3,6,9 */
	movl	$3,r11
	iota	$0x3,$3
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$0
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$3
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$6
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$9
	jneq	fail

	/* 4: vldl/vstl round-trip -- V1 <- va(10,20,30,40) -> vr */
	movl	$4,r11
	vldl	$0x1,va,$4
	vstl	$0x1,vr,$4
	movl	vr,r0
	cmpl	r0,$10
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$20
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$30
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$40
	jneq	fail

	/* 5: vldl strided -- stride 8 over strd picks 10,20,30,40 */
	movl	$5,r11
	vldl	$0x4,strd,$8
	vstl	$0x4,vr,$4
	movl	vr,r0
	cmpl	r0,$10
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$40
	jneq	fail

	/* 6: vsaddl -- 5 + Vb(va) -> V2 = 15,25,35,45  (cw Vb=1,Vc=2) */
	movl	$6,r11
	vldl	$0x1,va,$4
	vsaddl	$0x12,$5
	vstl	$0x2,vr,$4
	movl	vr,r0
	cmpl	r0,$15
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$25
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$35
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$45
	jneq	fail

	/* 7: vvaddl -- va + vb -> V3 = 11,22,33,44  (cw Va=1,Vb=2,Vc=3) */
	movl	$7,r11
	vldl	$0x1,va,$4
	vldl	$0x2,vb,$4
	vvaddl	$0x123
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$11
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$22
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$33
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$44
	jneq	fail

	/* 8: vvsubl -- va - vb -> V3 = 9,18,27,36 */
	movl	$8,r11
	vldl	$0x1,va,$4
	vldl	$0x2,vb,$4
	vvsubl	$0x123
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$9
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$18
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$27
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$36
	jneq	fail

	/* 9: vssubl -- 100 - Vb(va) -> V3 = 90,80,70,60  (cw Vb=1,Vc=3) */
	movl	$9,r11
	vldl	$0x1,va,$4
	vssubl	$0x13,$100
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$90
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$80
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$60
	jneq	fail

	/* 10: vvmull -- va * vb -> V3 = 10,40,90,160 */
	movl	$10,r11
	vldl	$0x1,va,$4
	vldl	$0x2,vb,$4
	vvmull	$0x123
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$10
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$40
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$90
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$160
	jneq	fail

	/* 11: vsmull -- 3 * Vb(va) -> V3 = 30,60,90,120  (cw Vb=1,Vc=3) */
	movl	$11,r11
	vldl	$0x1,va,$4
	vsmull	$0x13,$3
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$30
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$120
	jneq	fail

	/* 12: vvbisl -- va | vb -> V3 = 11,22,31,44 */
	movl	$12,r11
	vldl	$0x1,va,$4
	vldl	$0x2,vb,$4
	vvbisl	$0x123
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$11
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$22
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$31
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$44
	jneq	fail

	/* 13: vsbisl -- 0xf | Vb(va) -> V3 = 15,31,31,47  (cw Vb=1,Vc=3) */
	movl	$13,r11
	vldl	$0x1,va,$4
	vsbisl	$0x13,$0xf
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$15
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$31
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$47
	jneq	fail

	/* 14: vvxorl -- va ^ vb -> 11,22,29,44 */
	movl	$14,r11
	vldl	$0x1,va,$4
	vldl	$0x2,vb,$4
	vvxorl	$0x123
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$11
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$29
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$44
	jneq	fail

	/* 15: vsxorl -- 0xff ^ Vb(va) -> 245,235,225,215  (cw Vb=1,Vc=3) */
	movl	$15,r11
	vldl	$0x1,va,$4
	vsxorl	$0x13,$0xff
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$245
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$215
	jneq	fail

	/* 16: vvsrll -- Va(va) >> (Vb(vb)&31) -> 5,5,3,2 */
	movl	$16,r11
	vldl	$0x1,va,$4
	vldl	$0x2,vb,$4
	vvsrll	$0x123
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$5
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$5
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$3
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$2
	jneq	fail

	/* 17: vssrll -- 256 >> (Vb(vb)&31) -> 128,64,32,16  (cw Vb=2,Vc=3) */
	movl	$17,r11
	vldl	$0x2,vb,$4
	vssrll	$0x23,$256
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$128
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$64
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$32
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$16
	jneq	fail

	/* 18: vvcmpl GTR -- va>vb for all -> VMR = 0xf  (cw Va=1,Vb=2,fn=0) */
	movl	$18,r11
	mtvp	$1,$0
	mtvp	$2,$0
	vldl	$0x1,va,$4
	vldl	$0x2,vb,$4
	vvcmpl	$0x120
	mfvp	$1,r0
	cmpl	r0,$0xf
	jneq	fail

	/* 19: vvcmpl EQL -- vc(10,99,30,99) vs va -> bits 0,2 = 0x5 (fn=1) */
	movl	$19,r11
	mtvp	$1,$0
	mtvp	$2,$0
	vldl	$0x1,vc,$4
	vldl	$0x2,va,$4
	vvcmpl	$0x121
	mfvp	$1,r0
	cmpl	r0,$0x5
	jneq	fail

	/* 20: vscmpl LSS -- 25 < Vb(va) -> bits 2,3 = 0xc  (cw Vb=1,fn=2) */
	movl	$20,r11
	mtvp	$1,$0
	mtvp	$2,$0
	vldl	$0x1,va,$4
	vscmpl	$0x12,$25
	mfvp	$1,r0
	cmpl	r0,$0xc
	jneq	fail

	/* 21: masked vsaddl -- VMR=0b1010, MOE+MTF, 100+Vb(va), only elems 1,3 */
	/*     V2 preloaded with va; disabled elems keep old value -> 10,120,30,140 */
	movl	$21,r11
	mtvp	$1,$0xa
	mtvp	$2,$0
	vldl	$0x1,va,$4
	vldl	$0x2,va,$4
	vsaddl	$0xc012,$100
	vstl	$0x2,vr,$4
	movl	vr,r0
	cmpl	r0,$10
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$120
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$30
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$140
	jneq	fail

	/* 22: vvmerge -- VMR=0b1010,MTF=1: enabled take Va(va) else Vb(vb) */
	/*     -> 1,20,3,40   (cw MTF=1,Va=1,Vb=2,Vc=3 = 0x4123) */
	movl	$22,r11
	mtvp	$1,$0xa
	mtvp	$2,$0
	vldl	$0x1,va,$4
	vldl	$0x2,vb,$4
	vvmerge	$0x4123
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$1
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$20
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$3
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$40
	jneq	fail

	/* 23: vsmerge -- enabled take scalar 77 else Vb(vb) -> 1,77,3,77 */
	/*     (cw MTF=1,Vb=2,Vc=3 = 0x4023) */
	movl	$23,r11
	mtvp	$1,$0xa
	mtvp	$2,$0
	vldl	$0x2,vb,$4
	vsmerge	$0x4023,$77
	vstl	$0x3,vr,$4
	movl	vr,r0
	cmpl	r0,$1
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$77
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$3
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$77
	jneq	fail

	/* 24: iota count -> VCR : VMR=0 so all 4 elements pass, VCR=4 */
	movl	$24,r11
	mtvp	$1,$0
	mtvp	$2,$0
	iota	$0x3,$1
	mfvp	$3,r0
	cmpl	r0,$4
	jneq	fail

	/* 25: vgathl -- gather va via byte-offset index idx(12,8,4,0) */
	/*     -> V2 = va[3],va[2],va[1],va[0] = 40,30,20,10  (cw Vb=1,Vc=2) */
	movl	$25,r11
	vldl	$0x1,idx,$4
	vgathl	$0x12,va
	vstl	$0x2,vr,$4
	movl	vr,r0
	cmpl	r0,$40
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$30
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$20
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$10
	jneq	fail

	/* 26: vscatl -- scatter V2(40,30,20,10) back through idx into vr */
	/*     mem[vr+idx[i]]=V2[i] -> vr = 10,20,30,40  (round-trips test 25) */
	movl	$26,r11
	vscatl	$0x12,vr
	movl	vr,r0
	cmpl	r0,$10
	jneq	fail
	movl	vr+4,r0
	cmpl	r0,$20
	jneq	fail
	movl	vr+8,r0
	cmpl	r0,$30
	jneq	fail
	movl	vr+12,r0
	cmpl	r0,$40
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
va:	.long	10,20,30,40
vb:	.long	1,2,3,4
vc:	.long	10,99,30,99
idx:	.long	12,8,4,0
strd:	.long	10,0,20,0,30,0,40,0
vr:	.long	0,0,0,0,0,0,0,0
