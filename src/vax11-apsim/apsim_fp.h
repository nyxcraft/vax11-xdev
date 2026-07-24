/* clang-format off -- dense opcode dispatch table; keep it scannable. */
/*
 * apsim_fp.h -- part of apsim.c: one translation unit, #included in order
 * (see apsim.c); NOT a standalone header.
 *
 * F/D/G/H floating-point dispatch, computed bit-exactly in software via
 * the shared vaxfp.h (no host float/double is used anywhere in emulation,
 * so results are identical on every host).  Kept dense: a decode table.
 */
/* ---- FP11 floating point ----------------------------------------------- *
 * VAX F/D formats: sign, 8-bit excess-128 exponent, hidden-1 fraction,
 * stored word-swapped.  The normalized fraction is in [0.5,1) -- the hidden
 * bit has weight 1/2 -- so a stored (sign,exp,frac) denotes
 *   (1 + frac/2^fbits) * 2^(exp-129)
 * (the -129, not -128, is the /2 for the hidden bit being the half place;
 * getting this wrong made every constant read 2x too large). */
/* (The former host-`double` VAX-float converters lived here.  All FP is now
 * done bit-exactly in software via cross/vaxfp.h -- no host float/double is
 * used anywhere in the instruction emulation, so results are identical on
 * every host.) */
/* ---- bit-exact (softfloat) helpers: unpack raw operand, store Vfp, set CC --
 * The host-double path above is 3 mantissa bits short of VAX D and does not
 * reproduce real-VAX results; these use vaxfp.h so add/sub/mul/div/cmp/mov/mneg
 * and F<->D/int converts are bit-for-bit correct (verified: apsim then rebuilds
 * the genuine libnm.a byte-for-byte). */
static Vfp vfp_op(struct opnd *o, int isd)
{ return isd ? vfp_unpack_d(o->val,o->val2) : vfp_unpack_f(o->val); }
static void vfp_setcc(Vfp v)
{ CC_N = (v.cls==VFP_NORM && v.sign); CC_Z = (v.cls==VFP_ZERO); CC_V=0; CC_C=0; }
static int vfp_store(struct opnd *o, Vfp v, int isd)
{
	if(isd){ uint32_t lo,hi; vfp_pack_d(v,&lo,&hi); store_opnd_q(o,lo,hi); }
	else store_opnd(o, TYPF, vfp_pack_f(v));
	vfp_setcc(v); return 1;
}
/* G_floating (0xFD escape, 8 bytes): reuses Vfp/vaxfp; opcode low byte mirrors
 * the F range (addg2=0x40 like addf2, movg=0x50 like movf).  H_floating uses
 * the 128-bit Hfp path over the 16-byte (val..val4) operand descriptor. */
static Vfp vfp_op_g(struct opnd *o){ return vfp_unpack_g(o->val, o->val2); }
static int vfp_store_g(struct opnd *o, Vfp v)
{ uint32_t lo,hi; vfp_pack_g(v,&lo,&hi); store_opnd_q(o,lo,hi); vfp_setcc(v); return 1; }
static Hfp hfp_op(struct opnd *o){ return hfp_unpack(o->val,o->val2,o->val3,o->val4); }
static void hfp_setcc(Hfp v){ CC_N=(v.cls==VFP_NORM&&v.sign); CC_Z=(v.cls==VFP_ZERO); CC_V=0; CC_C=0; }
static int hfp_store(struct opnd *o, Hfp v)
{ uint32_t a,b,c,d; hfp_pack(v,&a,&b,&c,&d); store_opnd_o(o,a,b,c,d); hfp_setcc(v); return 1; }

static int fp_dispatch_gh(int op, struct opnd *ops)
{
	switch(op){
	/* ---- G arithmetic (2- & 3-operand; sub/div = ops[1] OP ops[0]) ---- */
	case 0x140: return vfp_store_g(&ops[1], vfp_add(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x141: return vfp_store_g(&ops[2], vfp_add(vfp_op_g(&ops[0]),vfp_op_g(&ops[1]),VAXFP_FBITS_G));
	case 0x142: return vfp_store_g(&ops[1], vfp_sub(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x143: return vfp_store_g(&ops[2], vfp_sub(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x144: return vfp_store_g(&ops[1], vfp_mul(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x145: return vfp_store_g(&ops[2], vfp_mul(vfp_op_g(&ops[0]),vfp_op_g(&ops[1]),VAXFP_FBITS_G));
	case 0x146: return vfp_store_g(&ops[1], vfp_div(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x147: return vfp_store_g(&ops[2], vfp_div(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x150: return vfp_store_g(&ops[1], vfp_op_g(&ops[0]));			/* movg  */
	case 0x152: return vfp_store_g(&ops[1], vfp_neg(vfp_op_g(&ops[0])));		/* mnegg */
	case 0x153: vfp_setcc(vfp_op_g(&ops[0])); return 1;				/* tstg  */
	case 0x151: { int c=vfp_cmp(vfp_op_g(&ops[0]),vfp_op_g(&ops[1]));		/* cmpg  */
		CC_N=c<0; CC_Z=c==0; CC_V=0; CC_C=0; return 1; }
	/* ---- G conversions ---- */
	case 0x133: return vfp_store(&ops[1], vfp_round_to(vfp_op_g(&ops[0]),VAXFP_FBITS_F), 0);	/* cvtgf */
	case 0x199: return vfp_store_g(&ops[1], vfp_unpack_f(ops[0].val));		/* cvtfg */
	case 0x14c: return vfp_store_g(&ops[1], vfp_from_long((int8_t)ops[0].val));	/* cvtbg */
	case 0x14d: return vfp_store_g(&ops[1], vfp_from_long((int16_t)ops[0].val));	/* cvtwg */
	case 0x14e: return vfp_store_g(&ops[1], vfp_from_long((int32_t)ops[0].val));	/* cvtlg */
	case 0x148: { int32_t r=vfp_to_long(vfp_op_g(&ops[0]),0); store_opnd(&ops[1],TYPB,r&0xff); setNZ((int8_t)r);CC_V=0;CC_C=0; return 1; } /* cvtgb */
	case 0x149: { int32_t r=vfp_to_long(vfp_op_g(&ops[0]),0); store_opnd(&ops[1],TYPW,r&0xffff); setNZ((int16_t)r);CC_V=0;CC_C=0; return 1; } /* cvtgw */
	case 0x14a: { int32_t r=vfp_to_long(vfp_op_g(&ops[0]),0); store_opnd(&ops[1],TYPL,r); setNZ(r);CC_V=0;CC_C=0; return 1; }		/* cvtgl  */
	case 0x14b: { int32_t r=vfp_to_long(vfp_op_g(&ops[0]),1); store_opnd(&ops[1],TYPL,r); setNZ(r);CC_V=0;CC_C=0; return 1; }		/* cvtrgl */
	case 0x14f: {	/* acbg limit,add,index.m,disp -- add then compare-and-branch */
		Vfp lim=vfp_op_g(&ops[0]), add=vfp_op_g(&ops[1]), idx=vfp_op_g(&ops[2]);
		idx=vfp_add(idx,add,VAXFP_FBITS_G); vfp_store_g(&ops[2],idx);
		if(add.sign ? vfp_cmp(idx,lim)>=0 : vfp_cmp(idx,lim)<=0) R[15]=ops[3].addr;
		return 1; }
	case 0x155: {	/* polyg x, degree, tbl -> r0:r1 (Horner, like polyd) */
		Vfp x=vfp_op_g(&ops[0]), acc=vfp_zero(); int deg=ops[1].val&0xffff, k;
		uint32_t tbl=ops[2].addr, lo, hi;
		for(k=0;k<=deg;k++){
			Vfp c=vfp_unpack_g(r32(tbl+k*8), r32(tbl+k*8+4));
			acc=vfp_add(vfp_mul(acc,x,VAXFP_FBITS_G), c, VAXFP_FBITS_G);
		}
		vfp_pack_g(acc,&lo,&hi); R[0]=lo; R[1]=hi; R[2]=0; R[3]=tbl;
		vfp_setcc(acc); return 1; }
	case 0x154: {	/* emodg mulr, mulrx.rw, muld, int.wl, fract.wg */
		Vfp mulr=vfp_op_g(&ops[0]), muld=vfp_op_g(&ops[2]);
		Vfp prod=vfp_mul(mulr,muld,VAXFP_FBITS_G);	/* mulrx extension bits ignored */
		int32_t ip=vfp_to_long(prod,0);
		Vfp fp=vfp_sub(prod, vfp_from_long(ip), VAXFP_FBITS_G);
		store_opnd(&ops[3],TYPL,(uint32_t)ip); vfp_store_g(&ops[4],fp);
		return 1; }

	/* ---- H_floating (128-bit) + octaword move/clear ---- */
	case 0x160: return hfp_store(&ops[1], hfp_add(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* addh2 */
	case 0x161: return hfp_store(&ops[2], hfp_add(hfp_op(&ops[0]),hfp_op(&ops[1])));	/* addh3 */
	case 0x162: return hfp_store(&ops[1], hfp_sub(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* subh2 */
	case 0x163: return hfp_store(&ops[2], hfp_sub(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* subh3 */
	case 0x164: return hfp_store(&ops[1], hfp_mul(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* mulh2 */
	case 0x165: return hfp_store(&ops[2], hfp_mul(hfp_op(&ops[0]),hfp_op(&ops[1])));	/* mulh3 */
	case 0x166: return hfp_store(&ops[1], hfp_div(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* divh2 */
	case 0x167: return hfp_store(&ops[2], hfp_div(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* divh3 */
	case 0x170: return hfp_store(&ops[1], hfp_op(&ops[0]));				/* movh  */
	case 0x172: return hfp_store(&ops[1], hfp_neg(hfp_op(&ops[0])));			/* mnegh */
	case 0x173: hfp_setcc(hfp_op(&ops[0])); return 1;				/* tsth  */
	case 0x171: { int c=hfp_cmp(hfp_op(&ops[0]),hfp_op(&ops[1]));			/* cmph  */
		CC_N=c<0; CC_Z=c==0; CC_V=0; CC_C=0; return 1; }
	case 0x17c: store_opnd_o(&ops[0],0,0,0,0); CC_N=0;CC_Z=1;CC_V=0;CC_C=0; return 1;	/* clrh/clro */
	case 0x17e: store_opnd(&ops[1],TYPL,ops[0].addr);				/* movah/movao */
		CC_N=((int32_t)ops[0].addr<0); CC_Z=(ops[0].addr==0); CC_V=0; return 1;
	case 0x17f: R[SP]-=4; w32(R[SP],ops[0].addr);					/* pushah/pushao */
		CC_N=((int32_t)ops[0].addr<0); CC_Z=(ops[0].addr==0); CC_V=0; return 1;
	case 0x17d: {	/* movo: raw octaword (16-byte) move */
		uint32_t a=ops[0].val,b=ops[0].val2,c=ops[0].val3,d=ops[0].val4;
		store_opnd_o(&ops[1],a,b,c,d);
		CC_N=((int32_t)d<0); CC_Z=(!a&&!b&&!c&&!d); CC_V=0;CC_C=0; return 1; }
	case 0x16c: return hfp_store(&ops[1], hfp_from_long((int8_t)ops[0].val));	/* cvtbh */
	case 0x16d: return hfp_store(&ops[1], hfp_from_long((int16_t)ops[0].val));	/* cvtwh */
	case 0x16e: return hfp_store(&ops[1], hfp_from_long((int32_t)ops[0].val));	/* cvtlh */
	case 0x168: { int32_t r=hfp_to_long(hfp_op(&ops[0]),0); store_opnd(&ops[1],TYPB,r&0xff); setNZ((int8_t)r);CC_V=0;CC_C=0; return 1; }	/* cvthb */
	case 0x169: { int32_t r=hfp_to_long(hfp_op(&ops[0]),0); store_opnd(&ops[1],TYPW,r&0xffff); setNZ((int16_t)r);CC_V=0;CC_C=0; return 1; }	/* cvthw */
	case 0x16a: { int32_t r=hfp_to_long(hfp_op(&ops[0]),0); store_opnd(&ops[1],TYPL,r); setNZ(r);CC_V=0;CC_C=0; return 1; }	/* cvthl  */
	case 0x16b: { int32_t r=hfp_to_long(hfp_op(&ops[0]),1); store_opnd(&ops[1],TYPL,r); setNZ(r);CC_V=0;CC_C=0; return 1; }	/* cvtrhl */
	case 0x198: return hfp_store(&ops[1], vfp_to_hfp(vfp_unpack_f(ops[0].val)));			/* cvtfh */
	case 0x132: return hfp_store(&ops[1], vfp_to_hfp(vfp_unpack_d(ops[0].val,ops[0].val2)));		/* cvtdh */
	case 0x156: return hfp_store(&ops[1], vfp_to_hfp(vfp_unpack_g(ops[0].val,ops[0].val2)));		/* cvtgh */
	case 0x1f6: return vfp_store(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])),VAXFP_FBITS_F), 0);	/* cvthf */
	case 0x1f7: return vfp_store(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])),VAXFP_FBITS_D), 1);	/* cvthd */
	case 0x176: return vfp_store_g(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])),VAXFP_FBITS_G));	/* cvthg */
	case 0x16f: {	/* acbh limit,add,index.m,disp */
		Hfp lim=hfp_op(&ops[0]), add=hfp_op(&ops[1]), idx=hfp_op(&ops[2]);
		idx=hfp_add(idx,add); hfp_store(&ops[2],idx);
		if(add.sign ? hfp_cmp(idx,lim)>=0 : hfp_cmp(idx,lim)<=0) R[15]=ops[3].addr;
		return 1; }
	case 0x175: {	/* polyh x, degree, tbl -> r0:r3 */
		Hfp x=hfp_op(&ops[0]), acc=hfp_zero(); int deg=ops[1].val&0xffff, k;
		uint32_t tbl=ops[2].addr, a,b,c,d;
		for(k=0;k<=deg;k++){ Hfp cf=hfp_unpack(r32(tbl+k*16),r32(tbl+k*16+4),r32(tbl+k*16+8),r32(tbl+k*16+12));
			acc=hfp_add(hfp_mul(acc,x),cf); }
		hfp_pack(acc,&a,&b,&c,&d); R[0]=a;R[1]=b;R[2]=c;R[3]=d; R[4]=0;R[5]=tbl; hfp_setcc(acc); return 1; }
	case 0x174: {	/* emodh mulr,mulrx.rw,muld,int.wl,fract.wh */
		Hfp mulr=hfp_op(&ops[0]), muld=hfp_op(&ops[2]), prod=hfp_mul(mulr,muld);
		int32_t ip=hfp_to_long(prod,0); Hfp fp=hfp_sub(prod,hfp_from_long(ip));
		store_opnd(&ops[3],TYPL,(uint32_t)ip); hfp_store(&ops[4],fp); return 1; }
	}
	return 0;
}

