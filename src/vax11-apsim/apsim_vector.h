/* clang-format off -- dense opcode dispatch table; keep it scannable. */
/*
 * apsim_vector.h -- part of apsim.c: one translation unit, #included in order
 * (see apsim.c); NOT a standalone header.
 *
 * The VAX Vector Architecture (VAX 6000-400 / 9000): the vector register
 * file, VLR/VMR/VCR control, and the vector-instruction dispatch.
 * Kept dense: a decode table.
 */
/* ---- VAX Vector Architecture (VAX 6000-400 / 9000) -------------------------
 * 16 vector registers V0-V15, each 64 elements x 64 bits; VLR (7-bit length),
 * VMR (64-bit mask, one bit per element), VCR (7-bit count).  All ops ride the
 * 0xFD escape (opcode 0x1xx; see as/instrs.esc).  The Va/Vb/Vc register numbers
 * and the mask/exception flags are packed into a 16-bit VECTOR CONTROL WORD --
 * a normal read operand (ops[0]): <15>MOE <14>MTF <13>MI/EXC <12>0 <11:8>Va
 * <7:4>Vb <3:0>Vc.  Semantics per the VSI VAX MACRO & Instruction Set Ref, Ch10:
 * VV = Va OP Vb -> Vc; VS = scalar OP Vb -> Vc; masked so only elements i<VLR
 * with VMR<i> matching MTF (when MOE=1) are written.  Float uses vaxfp softfloat.
 */
static uint64_t Vreg[16][64];	/* [register][element] */
static int Vlr = 0;		/* vector length register (0..64) */
static uint64_t Vmr = 0;	/* vector mask register (bit i = element i) */
static int Vcr = 0;		/* vector count register */

static Vfp vec_unpack(uint64_t e, int dt)	/* dt: 1=G,2=F,3=D */
{
	if(dt==2) return vfp_unpack_f((uint32_t)e);
	if(dt==1) return vfp_unpack_g((uint32_t)e, (uint32_t)(e>>32));
	return vfp_unpack_d((uint32_t)e, (uint32_t)(e>>32));
}
static uint64_t vec_pack(Vfp v, int dt)
{
	uint32_t lo,hi;
	if(dt==2) return vfp_pack_f(v);
	if(dt==1) vfp_pack_g(v,&lo,&hi); else vfp_pack_d(v,&lo,&hi);
	return (uint64_t)lo | ((uint64_t)hi<<32);
}
static int vec_fbits(int dt){ return dt==2?VAXFP_FBITS_F : dt==1?VAXFP_FBITS_G : VAXFP_FBITS_D; }

static int vec_dispatch(int op, struct opnd *ops)
{
	int byte = op & 0xff, i;

	/* ---- processor-register moves + sync (no control word) ----
	 * MTVP/MFVP regnum codes are an apsim convention (0=VLR,1=VMRLO,2=VMRHI,
	 * 3=VCR); the real VMS codes live in a manual figure and only matter for
	 * running genuine VMS vector binaries, which is out of scope. */
	if(byte==0xa9){	/* mtvp regnum.rw, src.rl */
		int reg=ops[0].val&0xffff; uint32_t v=ops[1].val;
		switch(reg){
		case 0: Vlr = v>64?64:(int)(v&0x7f); break;
		case 1: Vmr = (Vmr & ~0xffffffffULL) | v; break;
		case 2: Vmr = (Vmr & 0xffffffffULL) | ((uint64_t)v<<32); break;
		case 3: Vcr = v & 0x7f; break;
		}
		return 1; }
	if(byte==0x31){	/* mfvp regnum.rw, dst.wl */
		int reg=ops[0].val&0xffff; uint32_t v=0;
		switch(reg){
		case 0: v=Vlr; break; case 1: v=(uint32_t)Vmr; break;
		case 2: v=(uint32_t)(Vmr>>32); break; case 3: v=Vcr; break;
		}
		store_opnd(&ops[1],TYPL,v); return 1; }
	if(byte==0xa8) return 1;	/* vsync: single-threaded, in-order sim -> no-op */

	/* everything else: ops[0] = 16-bit vector control word */
	{
	int cw = ops[0].val & 0xffff;
	int Vc=cw&0xf, Vb=(cw>>4)&0xf, Va=(cw>>8)&0xf;
	int moe=(cw>>15)&1, mtf=(cw>>14)&1;
	#define VECON(i)  (!moe || (((Vmr>>(i))&1)==(unsigned)mtf))

	/* memory: strided load/store (base+ i*stride) and gather/scatter (base+Vb[i]) */
	if(byte==0x34||byte==0x36||byte==0x9c||byte==0x9e){	/* vldl/vldq/vstl/vstq */
		uint32_t base=ops[1].addr; int32_t stride=(int32_t)ops[2].val;
		int isq=(byte==0x36||byte==0x9e), isst=(byte==0x9c||byte==0x9e);
		for(i=0;i<Vlr;i++){ if(!VECON(i)) continue; uint32_t a=base+(uint32_t)(i*stride);
			if(isst){ w32(a,(uint32_t)Vreg[Vc][i]); if(isq) w32(a+4,(uint32_t)(Vreg[Vc][i]>>32)); }
			else { uint64_t e=r32(a); if(isq) e|=((uint64_t)r32(a+4)<<32); Vreg[Vc][i]=e; } }
		return 1; }
	if(byte==0x35||byte==0x37||byte==0x9d||byte==0x9f){	/* vgathl/vgathq/vscatl/vscatq */
		uint32_t base=ops[1].addr; int isq=(byte==0x37||byte==0x9f), issc=(byte==0x9d||byte==0x9f);
		for(i=0;i<Vlr;i++){ if(!VECON(i)) continue; uint32_t a=base+(uint32_t)Vreg[Vb][i];
			if(issc){ w32(a,(uint32_t)Vreg[Vc][i]); if(isq) w32(a+4,(uint32_t)(Vreg[Vc][i]>>32)); }
			else { uint64_t e=r32(a); if(isq) e|=((uint64_t)r32(a+4)<<32); Vreg[Vc][i]=e; } }
		return 1; }

	/* iota: masked-compressed index*stride vector, count -> VCR */
	if(byte==0xed){ int32_t stride=(int32_t)ops[1].val; int j=0;
		for(i=0;i<Vlr;i++) if((int)((Vmr>>i)&1)==mtf) Vreg[Vc][j++]=(uint32_t)(i*stride);
		Vcr=j; return 1; }

	/* merge: enabled elements take Va/scalar, others take Vb */
	if(byte==0xee||byte==0xef){ int vs=(byte==0xef); uint64_t sc=vs?(uint64_t)ops[1].val:0;
		for(i=0;i<Vlr;i++){ int en=((int)((Vmr>>i)&1)==mtf);
			Vreg[Vc][i]= en ? (vs?sc:Vreg[Va][i]) : Vreg[Vb][i]; }
		return 1; }

	if(byte==0xec) return 1;	/* vvcvt: convert-function codes are in a manual
					 * figure (not in the text); recognized, deferred. */

	int vs=byte&1;			/* odd opcode = vector-scalar */
	int dt=(byte>>1)&3;		/* 0=L,1=G,2=F,3=D */
	int grp=byte&0xf8;		/* operation group: 80 add,88 sub,a0 mul,a8 div,c0 cmp */
	uint64_t sc = vs ? ((dt==0||dt==2) ? (uint64_t)ops[1].val
			   : ((uint64_t)ops[1].val | ((uint64_t)ops[1].val2<<32))) : 0;

	/* compare: set VMR<i> from the relation (compare fn in cw<3:0>).  Codes
	 * 1..6 = GTR/EQL/GEQ/LSS/NEQ/LEQ (apsim convention; real codes are in a
	 * manual figure, immaterial since we encode and decode both sides). */
	if(grp==0xc0){ int fn=cw&0xf;
		for(i=0;i<Vlr;i++){ if(!VECON(i)) continue;
			uint64_t a=vs?sc:Vreg[Va][i], b=Vreg[Vb][i]; int rel,t;
			if(dt==0){ int32_t x=(int32_t)a,y=(int32_t)b; rel=x<y?-1:x>y?1:0; }
			else rel=vfp_cmp(vec_unpack(a,dt),vec_unpack(b,dt));
			switch(fn){ case 1:t=rel>0;break; case 2:t=rel==0;break; case 3:t=rel>=0;break;
				    case 4:t=rel<0;break; case 5:t=rel!=0;break; case 6:t=rel<=0;break; default:t=0; }
			if(t) Vmr|=(1ULL<<i); else Vmr&=~(1ULL<<i); }
		return 1; }

	/* arithmetic + logical/shift, element-wise under mask */
	for(i=0;i<Vlr;i++){ if(!VECON(i)) continue;
		uint64_t a=vs?sc:Vreg[Va][i], b=Vreg[Vb][i], r;
		if(dt==0 && byte>=0xc8){		/* longword logical/shift */
			uint32_t x=(uint32_t)a,y=(uint32_t)b,z;
			switch(byte&0xfe){
			case 0xc8: z=x|y; break;	/* bis */
			case 0xcc: z=y&~x; break;	/* bic: Vb AND NOT Va */
			case 0xe8: z=x^y; break;	/* xor */
			case 0xe0: z=x>>(y&31); break;	/* srl */
			case 0xe4: z=x<<(y&31); break;	/* sll */
			default: z=0; break; }
			r=(uint64_t)z | (b & 0xffffffff00000000ULL);	/* Vb<63:32> passthrough */
		} else if(dt==0){			/* longword integer add/sub/mul */
			uint32_t x=(uint32_t)a,y=(uint32_t)b,z;
			z = grp==0x80?x+y : grp==0x88?x-y : x*y;	/* add/sub/mul */
			r=(uint64_t)z;
		} else {				/* F/D/G float add/sub/mul/div */
			Vfp fa=vec_unpack(a,dt), fb=vec_unpack(b,dt), fr; int fbn=vec_fbits(dt);
			fr = grp==0x80?vfp_add(fa,fb,fbn) : grp==0x88?vfp_sub(fa,fb,fbn)
			   : grp==0xa0?vfp_mul(fa,fb,fbn) : vfp_div(fa,fb,fbn);
			r=vec_pack(fr,dt);
		}
		Vreg[Vc][i]=r;
	}
	return 1;
	#undef VECON
	}
}

static int fp_dispatch(int op, struct opnd *ops, int type)
{
	if(op & 0x100){
		int b=op&0xff;	/* vector ops share the 0xFD escape with G/H; route by byte */
		if(b==0x31||(b>=0x34&&b<=0x37)||(b>=0x80&&b<=0x8f)||(b>=0x9c&&b<=0x9f)||
		   (b>=0xa0&&b<=0xaf)||(b>=0xc0&&b<=0xef))
			return vec_dispatch(op, ops);
		return fp_dispatch_gh(op, ops);	/* 0xFD-escape G/H_floating */
	}
	switch(op){
	case 0x40: case 0x60:	/* addf2/addd2 */
	case 0x41: case 0x61:	/* addf3/addd3 */
	case 0x42: case 0x62:	/* subf2/subd2 */
	case 0x43: case 0x63:	/* subf3/subd3 */
	case 0x44: case 0x64:	/* mulf2/muld2 */
	case 0x45: case 0x65:	/* mulf3/muld3 */
	case 0x46: case 0x66:	/* divf2/divd2 */
	case 0x47: case 0x67:	/* divf3/divd3 */
	case 0x50: case 0x70:	/* movf/movd */
	case 0x51: case 0x71:	/* cmpf/cmpd */
	case 0x52: case 0x72:	/* mnegf/mnegd */
	case 0x53: case 0x73:	/* tstf/tstd */
	case 0x76:	/* cvtdf */
	case 0x56:	/* cvtfd */
		break;
	case 0x4f: case 0x6f: {	/* acbf/acbd  limit,add,index.m,disp.bw (soft) */
		int isd=(op&0x20)!=0, fb=isd?VAXFP_FBITS_D:VAXFP_FBITS_F;
		Vfp lim=vfp_op(&ops[0],isd), add=vfp_op(&ops[1],isd), idx=vfp_op(&ops[2],isd);
		idx=vfp_add(idx,add,fb); vfp_store(&ops[2],idx,isd);
		if(add.sign ? vfp_cmp(idx,lim)>=0 : vfp_cmp(idx,lim)<=0) R[15]=ops[3].addr;
		return 1; }
	case 0x4a: case 0x4b:	/* cvtfl/cvtrfl: F -> long (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_f(ops[0].val), op==0x4b);
		  store_opnd(&ops[1],TYPL,(uint32_t)r); setNZ(r);CC_V=0;CC_C=0; return 1; }
	case 0x6a: case 0x6b:	/* cvtdl/cvtrdl: D -> long (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_d(ops[0].val,ops[0].val2), op==0x6b);
		  store_opnd(&ops[1],TYPL,(uint32_t)r); setNZ(r);CC_V=0;CC_C=0; return 1; }
	case 0x4c:	/* cvtbf: byte -> F */
		return vfp_store(&ops[1], vfp_from_long((int8_t)ops[0].val), 0);
	case 0x4d:	/* cvtwf: word -> F */
		return vfp_store(&ops[1], vfp_from_long((int16_t)ops[0].val), 0);
	case 0x4e:	/* cvtlf: long -> F (bit-exact, rounds if >23 sig bits) */
		return vfp_store(&ops[1], vfp_from_long((int32_t)ops[0].val), 0);
	case 0x6c:	/* cvtbd: byte -> D */
		return vfp_store(&ops[1], vfp_from_long((int8_t)ops[0].val), 1);
	case 0x6d:	/* cvtwd: word -> D */
		return vfp_store(&ops[1], vfp_from_long((int16_t)ops[0].val), 1);
	case 0x6e:	/* cvtld: long -> D (bit-exact) */
		return vfp_store(&ops[1], vfp_from_long((int32_t)ops[0].val), 1);
	case 0x48:	/* cvtfb: F -> byte (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_f(ops[0].val),0); store_opnd(&ops[1],TYPB,r&0xff); setNZ((int8_t)r);CC_V=0;CC_C=0; return 1; }
	case 0x49:	/* cvtfw: F -> word (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_f(ops[0].val),0); store_opnd(&ops[1],TYPW,r&0xffff); setNZ((int16_t)r);CC_V=0;CC_C=0; return 1; }
	case 0x68:	/* cvtdb: D -> byte (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_d(ops[0].val,ops[0].val2),0); store_opnd(&ops[1],TYPB,r&0xff); setNZ((int8_t)r);CC_V=0;CC_C=0; return 1; }
	case 0x69:	/* cvtdw: D -> word (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_d(ops[0].val,ops[0].val2),0); store_opnd(&ops[1],TYPW,r&0xffff); setNZ((int16_t)r);CC_V=0;CC_C=0; return 1; }
	case 0x54: case 0x74: {	/* emodf/emodd: extended multiply, split int/fract (soft) */
		int isd=(op&0x20)!=0, fb=isd?VAXFP_FBITS_D:VAXFP_FBITS_F;
		Vfp mulr=vfp_op(&ops[0],isd), muld=vfp_op(&ops[2],isd);	/* mulrx (ops[1]) extension ignored */
		Vfp prod=vfp_mul(mulr,muld,fb);
		int32_t ip=vfp_to_long(prod,0);
		Vfp fp=vfp_sub(prod, vfp_from_long(ip), fb);
		store_opnd(&ops[3],TYPL,(uint32_t)ip); vfp_store(&ops[4],fp,isd);
		return 1; }
	case 0x55: case 0x75: {	/* polyf/polyd: Horner, result -> r0(:r1) (soft) */
		int isd=(op&0x20)!=0, step=isd?8:4, fb=isd?VAXFP_FBITS_D:VAXFP_FBITS_F, k;
		int degree=ops[1].val&0xffff; uint32_t tbl=ops[2].addr;
		Vfp x=vfp_op(&ops[0],isd), acc=vfp_zero();
		for(k=0;k<=degree;k++){
			Vfp c = isd ? vfp_unpack_d(r32(tbl+k*step),r32(tbl+k*step+4)) : vfp_unpack_f(r32(tbl+k*step));
			acc = vfp_add(vfp_mul(acc,x,fb), c, fb);
		}
		if(isd){ uint32_t lo,hi; vfp_pack_d(acc,&lo,&hi); R[0]=lo; R[1]=hi; }
		else R[0]=vfp_pack_f(acc);
		R[2]=0; R[3]=tbl; vfp_setcc(acc);
		return 1; }
	default: return 0;
	}
	{
		int isd = (op&0x20)!=0;
		int fb  = isd ? VAXFP_FBITS_D : VAXFP_FBITS_F;
		/* bit-exact softfloat.  ops[].val (+val2 for D) hold the raw VAX bits. */
		switch(op){
		case 0x56:	/* cvtfd: F -> D (exact widening) */
			return vfp_store(&ops[1], vfp_round_to(vfp_unpack_f(ops[0].val),VAXFP_FBITS_D), 1);
		case 0x76:	/* cvtdf: D -> F (rounds) */
			return vfp_store(&ops[1], vfp_round_to(vfp_unpack_d(ops[0].val,ops[0].val2),VAXFP_FBITS_F), 0);
		case 0x50: case 0x70:	/* movf/movd */
			return vfp_store(&ops[1], vfp_op(&ops[0],isd), isd);
		case 0x52: case 0x72:	/* mnegf/mnegd */
			return vfp_store(&ops[1], vfp_neg(vfp_op(&ops[0],isd)), isd);
		case 0x53: case 0x73:	/* tstf/tstd */
			vfp_setcc(vfp_op(&ops[0],isd)); return 1;
		case 0x51: case 0x71: {	/* cmpf/cmpd */
			int c=vfp_cmp(vfp_op(&ops[0],isd), vfp_op(&ops[1],isd));
			CC_N=(c<0); CC_Z=(c==0); CC_V=0; CC_C=0; return 1; }
		/* 2-op: dst OP= src (dst=ops[1],src=ops[0]).  3-op: dst = src2 OP src1
		 * (src1=ops[0],src2=ops[1],dst=ops[2]); non-commutative sub/div follow
		 * the integer subl3/divl3 convention (ops[1] OP ops[0]). */
		case 0x40: case 0x60: return vfp_store(&ops[1], vfp_add(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x41: case 0x61: return vfp_store(&ops[2], vfp_add(vfp_op(&ops[0],isd),vfp_op(&ops[1],isd),fb), isd);
		case 0x42: case 0x62: return vfp_store(&ops[1], vfp_sub(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x43: case 0x63: return vfp_store(&ops[2], vfp_sub(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x44: case 0x64: return vfp_store(&ops[1], vfp_mul(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x45: case 0x65: return vfp_store(&ops[2], vfp_mul(vfp_op(&ops[0],isd),vfp_op(&ops[1],isd),fb), isd);
		case 0x46: case 0x66: return vfp_store(&ops[1], vfp_div(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x47: case 0x67: return vfp_store(&ops[2], vfp_div(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		}
	}
	(void)type;
	return 1;
}

