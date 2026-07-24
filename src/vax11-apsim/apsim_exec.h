/* clang-format off -- dense opcode dispatch table; keep it scannable. */
/*
 * apsim_exec.h -- part of apsim.c: one translation unit, #included in order
 * (see apsim.c); NOT a standalone header.
 *
 * exec() -- the fetch / decode / execute loop, and the big per-opcode
 * instruction dispatch switch (integer/branch/bit-field/string/EIS...).
 * Kept dense: one line per opcode reads like the table it is.
 */
/*
 * apsim_exec.h -- the instruction execution core, #included into apsim.c.
 *
 * Each instruction: look up its operand signature in Optab (built from
 * as/instrs), decode every operand generically (loading read/modify
 * values, remembering write/modify targets, computing branch targets),
 * then a switch on the opcode implements the operation and stores results.
 */

/* condition-code helpers for the common 2/3-operand integer results */
static void cc_logical(uint32_t r, int type)
{ CC_N = (sext(r,type)<0); CC_Z = (maskby(r,type)==0); CC_V=0; }

/* branch if cond; disp target already in ops[last].addr for ACCB operand */
#define BRANCH(cond, tgt) do{ if(cond) R[PC]=(tgt); }while(0)

/* VAX variable-bit-field base: if the base operand is a register, the field
 * lives in that register (spilling into reg+1 for positions >=32); otherwise
 * it is in memory at the operand's address.  These instructions were the
 * first non-obvious emulation bug: "bbc $1,r2" tests a bit INSIDE r2, but a
 * naive memory-only reading dereferenced a garbage address and never
 * terminated stdio's buffer-drain loop. */
static int field_bit(struct opnd *o, uint32_t pos)
{
	if(o->isreg) return (R[(o->reg+(pos>>5))&15]>>(pos&31))&1;
	return (rb(o->addr+(pos>>3))>>(pos&7))&1;
}
static void field_setbit(struct opnd *o, uint32_t pos, int v)
{
	if(o->isreg){ int rn=(o->reg+(pos>>5))&15; uint32_t m=1u<<(pos&31);
		R[rn]= v? R[rn]|m : R[rn]&~m; return; }
	{ uint32_t ba=o->addr+(pos>>3); unsigned char m=1<<(pos&7),c=rb(ba);
	  wb(ba, v? c|m : c&~m); }
}
static uint32_t field_extract(struct opnd *o, int32_t pos, int size)
{
	uint32_t v=0; int k;
	for(k=0;k<size;k++) v |= (uint32_t)field_bit(o,(uint32_t)(pos+k))<<k;
	return v;
}

static void exec(void)
{
	struct opnd ops[6];
	for(;;){
		if(--PreemptCtr<=0){				/* preemption point: hand the GIL
					 * to a waiting sibling LWP so CPU-bound threads share.
					 * Always a small slice so a freshly created 2nd LWP starts
					 * getting turns within one slice; gil_yield is a no-op when
					 * nobody is waiting, so single-LWP pays only the counter. */
			PreemptCtr = PREEMPT_SLICE;
			if(Nlwp>1) gil_yield();
		}
		if(R[PC]==SIG_RET_MAGIC)			/* handler returned (sentinel) */
			do_sigreturn(SigDepth>0 ? SigSave[SigDepth-1].scp : 0);
		if(SigRaised) deliver_signals();		/* sendsig() between instructions */
		uint32_t opc_pc = R[PC];
		g_pcring[g_pcri] = opc_pc; g_pcri = (g_pcri+1)%PCRING_N;
		if(g_pcn < PCRING_N) g_pcn++;
		int op = rb(R[PC]++);
		struct opdef *od;
		int i, type=TYPL, na;
		if(op==0xfd){	/* ESCD: G_floating / H_floating 2-byte opcodes */
			op = 0x100 | rb(R[PC]++);
		} else if(op==0xff){	/* ESCF: bugw (FF FE) / bugl (FF FD) */
			op = 0x200 | rb(R[PC]++);
		} else if(op==0xfe){
			if(raise_fault(4)){ R[PC]=opc_pc; continue; }	/* -> SIGILL */
			die("escape opcode 0x%02x unimplemented (pc=0x%08x)", op, opc_pc);
		}
		od = &Optab[op];
		if(!od->seen){
			if(raise_fault(4)){ R[PC]=opc_pc; continue; }	/* -> SIGILL */
			die("unknown opcode 0x%03x (pc=0x%08x)", op, opc_pc);
		}
		na = od->nargs;

		if(Trace){
			fprintf(stderr,"%08x: %-8s %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x sp=%08x\n",
				opc_pc, od->name, R[0],R[1],R[2],R[3],R[4],R[5],R[6],R[7],R[8],R[9],R[10],R[11],R[SP]);
		}
		if(g_watch) g_pc = opc_pc;	/* for the APSIM_WATCH write watchpoint */
		/* decode all operands per the table signature */
		for(i=0;i<na;i++){
			int at=od->argt[i], access=at&ACCESSMASK, t=at&TYPMASK;
			decode_opnd(&R[PC], access, t, &ops[i]);
			if(i==0) type=t;	/* the dominant data type of the op */
		}

		switch(op){
		/* ---- no-ops / control ---- */
		case 0x01: break;			/* nop */
		case 0x00:	/* halt: privileged in user mode -> reserved-instruction fault */
			if(raise_fault(4)){ R[PC]=opc_pc; break; }	/* -> SIGILL */
			die("halt (pc=0x%08x)", opc_pc);
		case 0x2fd:	/* bugl (FF FD) -- always a reserved-instruction fault */
		case 0x2fe:	/* bugw (FF FE) -- always a reserved-instruction fault */
			if(raise_fault(4)){ R[PC]=opc_pc; break; }	/* -> SIGILL */
			die("bugcheck (reserved instruction fault) 0x%03x (pc=0x%08x)", op, opc_pc);
		case 0x03:	/* bpt -- breakpoint trap; deliver SIGTRAP to a guest handler
				 * (adb/sdb breakpoints), else stop.  Trap semantics: R[PC]
				 * already points past the bpt, so resume there. */
			if(raise_fault(5)) break;			/* -> SIGTRAP */
			die("breakpoint trap (SIGTRAP), no handler, at pc=0x%08x", opc_pc);
		case 0x02: {	/* rei -- return from exception/interrupt.  LEGAL in user
			 * mode: pops new PC and PSL from the stack (the CPU checks the
			 * new PSL cannot raise privilege).  NetBSD/vax libc uses it in
			 * its context-restore paths, so model the user-visible effect:
			 * take the PC and the condition codes from the popped PSL. */
			uint32_t npc=r32(R[SP]), npsl=r32(R[SP]+4);
			R[SP]+=8; R[PC]=npc;
			CC_C=npsl&1; CC_V=(npsl>>1)&1; CC_Z=(npsl>>2)&1; CC_N=(npsl>>3)&1;
			break; }
		/* Privileged / system-context instructions.  In the user mode apsim
		 * models these take a fault (reserved-to-privileged, or they need
		 * PSL/PCB/SCB/MMU state a user-mode simulator does not maintain) and
		 * never appear in a user program.  Recognized here only so the
		 * diagnostic names the instruction rather than "unimplemented opcode". */
		case 0x06:	/* ldpctx -- load process context (PCB) */
		case 0x07:	/* svpctx -- save process context (PCB) */
		case 0x0c:	/* prober -- probe read accessibility */
		case 0x0d:	/* probew -- probe write accessibility */
		case 0xda:	/* mtpr   -- move to processor register */
		case 0xdb:	/* mfpr   -- move from processor register */
		case 0xfc:	/* xfc    -- extended function call (implementation-reserved) */
			if(raise_fault(4)){ R[PC]=opc_pc; break; }	/* -> SIGILL */
			die("privileged/system instruction '%s' faults in user mode (pc=0x%08x)",
			    od->name, opc_pc);
		case 0xbd:	/* chme -- change mode to executive */
		case 0xbe:	/* chms -- change mode to supervisor */
		case 0xbf:	/* chmu -- change mode to user */
			if(raise_fault(4)){ R[PC]=opc_pc; break; }	/* -> SIGILL */
			die("change-mode '%s' unsupported: apsim models only chmk (user<->kernel syscalls) (pc=0x%08x)",
			    od->name, opc_pc);

		/* ---- MOV ---- */
		case 0x90: case 0xb0: case 0xd0: {	/* movb/movw/movl */
			uint32_t v=ops[0].val;
			store_opnd(&ops[1],type,v); cc_logical(v,type); break; }
		case 0x7d: {				/* movq */
			store_opnd_q(&ops[1], ops[0].val, ops[0].val2);
			CC_N=((int32_t)ops[0].val2<0); CC_Z=(ops[0].val==0&&ops[0].val2==0); CC_V=0; break; }

		/* ---- MOVZ / CVT (zero/sign extend & convert integer) ---- */
		case 0x9a: {	/* movzbl */ uint32_t v=ops[0].val&0xff; store_opnd(&ops[1],TYPL,v); cc_logical(v,TYPL); break; }
		case 0x9b: {	/* movzbw */ uint32_t v=ops[0].val&0xff; store_opnd(&ops[1],TYPW,v); cc_logical(v,TYPW); break; }
		case 0x3c: {	/* movzwl */ uint32_t v=ops[0].val&0xffff; store_opnd(&ops[1],TYPL,v); cc_logical(v,TYPL); break; }
		case 0x98: {	/* cvtbl */ int32_t v=(int8_t)ops[0].val; store_opnd(&ops[1],TYPL,v); setNZ(v);CC_V=0; break; }
		case 0x99: {	/* cvtbw */ int32_t v=(int8_t)ops[0].val; store_opnd(&ops[1],TYPW,v); setNZ((int16_t)v);CC_V=0; break; }
		case 0x32: {	/* cvtwl  (word->long, sign-extend) */ int32_t v=(int16_t)ops[0].val; store_opnd(&ops[1],TYPL,v); setNZ(v);CC_V=0; break; }
		case 0xf6: {	/* cvtlb */ int32_t s=(int32_t)ops[0].val; store_opnd(&ops[1],TYPB,s&0xff); setNZ((int8_t)s);CC_V=((int8_t)s!=s); break; }
		case 0xf7: {	/* cvtlw */ int32_t s=(int32_t)ops[0].val; store_opnd(&ops[1],TYPW,s&0xffff); setNZ((int16_t)s);CC_V=((int16_t)s!=s); break; }
		case 0x33: {	/* cvtwb  (word->byte, truncate) */ int32_t s=(int16_t)ops[0].val; store_opnd(&ops[1],TYPB,s&0xff); setNZ((int8_t)s);CC_V=((int8_t)s!=s); break; }

		/* ---- CLR ---- */
		case 0x94: store_opnd(&ops[0],TYPB,0); CC_N=0;CC_Z=1;CC_V=0; break;	/* clrb */
		case 0xb4: store_opnd(&ops[0],TYPW,0); CC_N=0;CC_Z=1;CC_V=0; break;	/* clrw */
		case 0xd4: store_opnd(&ops[0],TYPL,0); CC_N=0;CC_Z=1;CC_V=0; break;	/* clrl */
		case 0x7c: store_opnd_q(&ops[0],0,0); CC_N=0;CC_Z=1;CC_V=0; break;	/* clrq */

		/* ---- MOVA / PUSHA ---- */
		case 0x9e: store_opnd(&ops[1],TYPL,ops[0].addr); cc_logical(ops[0].addr,TYPL); break;	/* movab */
		case 0x3e: store_opnd(&ops[1],TYPL,ops[0].addr); cc_logical(ops[0].addr,TYPL); break;	/* movaw */
		case 0xde: store_opnd(&ops[1],TYPL,ops[0].addr); cc_logical(ops[0].addr,TYPL); break;	/* moval/movad */
		case 0x7e: store_opnd(&ops[1],TYPL,ops[0].addr); cc_logical(ops[0].addr,TYPL); break;	/* movaq */
		case 0x9f: R[SP]-=4; w32(R[SP],ops[0].addr); cc_logical(ops[0].addr,TYPL); break;	/* pushab */
		case 0x3f: R[SP]-=4; w32(R[SP],ops[0].addr); cc_logical(ops[0].addr,TYPL); break;	/* pushaw */
		case 0xdf: R[SP]-=4; w32(R[SP],ops[0].addr); cc_logical(ops[0].addr,TYPL); break;	/* pushal */
		case 0x7f: R[SP]-=4; w32(R[SP],ops[0].addr); cc_logical(ops[0].addr,TYPL); break;	/* pushaq */
		case 0xdd: R[SP]-=4; w32(R[SP],ops[0].val); cc_logical(ops[0].val,TYPL); break;	/* pushl */

		/* ---- index + queue (base-ISA integer; used by Pascal/list code) ---- */
		case 0x0a: {	/* index subscript,low,high,size,indexin,indexout */
			int32_t sub=(int32_t)ops[0].val, lo=(int32_t)ops[1].val, hi=(int32_t)ops[2].val;
			int32_t sz=(int32_t)ops[3].val, in=(int32_t)ops[4].val, out=(in+sub)*sz;
			store_opnd(&ops[5],TYPL,(uint32_t)out);
			/* subscript-range trap not delivered in user emulation; flag in C */
			setNZ(out); CC_V=0; CC_C=(sub<lo||sub>hi); break; }
		case 0x0e: {	/* insque entry,pred -- insert entry after pred (flink@0,blink@4) */
			uint32_t e=ops[0].addr, p=ops[1].addr, succ=r32(p);
			w32(e,succ); w32(e+4,p); w32(succ+4,e); w32(p,e);
			CC_N=0; CC_Z=(succ==p); CC_V=0; CC_C=(succ==p); break; }
		case 0x0f: {	/* remque entry,addr -- unlink entry, return its address */
			uint32_t e=ops[0].addr, succ=r32(e), pred=r32(e+4);
			w32(pred,succ); w32(succ+4,pred); store_opnd(&ops[1],TYPL,e);
			CC_N=0; CC_Z=(succ==pred); CC_V=0; CC_C=(e==succ); break; }
		/* Interlocked SELF-RELATIVE queues: header/entry links are signed
		 * longword byte-displacements relative to the link's own address
		 * (target = self + disp, mod 2^32; empty header.fwd == 0).  The
		 * secondary interlock (header.fwd bit 0) is always free on this
		 * uniprocessor user-mode sim, so C (insert) is always 0. */
		case 0x5c: {	/* insqhi entry,header -- insert at head */
			uint32_t E=ops[0].addr, H=ops[1].addr, fwd=r32(H), first=H+fwd;
			w32(E, first-E); w32(E+4, H-E); w32(first+4, E-first); w32(H, E-H);
			CC_N=0; CC_V=0; CC_C=0; CC_Z=(fwd==0); break; }
		case 0x5d: {	/* insqti entry,header -- insert at tail */
			uint32_t E=ops[0].addr, H=ops[1].addr, fwd=r32(H), last=H+r32(H+4);
			w32(E, H-E); w32(E+4, last-E); w32(last, E-last); w32(H+4, E-H);
			CC_N=0; CC_V=0; CC_C=0; CC_Z=(fwd==0); break; }
		case 0x5e: {	/* remqhi header,addr -- remove from head */
			uint32_t H=ops[0].addr, fwd=r32(H), E, next;
			if(fwd==0){ CC_N=0; CC_Z=1; CC_V=1; CC_C=0; break; }  /* empty */
			E=H+fwd; next=E+r32(E);
			w32(H, next-H); w32(next+4, H-next); store_opnd(&ops[1],TYPL,E);
			CC_N=0; CC_V=0; CC_C=0; CC_Z=(r32(H)==0); break; }
		case 0x5f: {	/* remqti header,addr -- remove from tail */
			uint32_t H=ops[0].addr, bwd=r32(H+4), E, prev;
			if(r32(H)==0){ CC_N=0; CC_Z=1; CC_V=1; CC_C=0; break; }  /* empty */
			E=H+bwd; prev=E+r32(E+4);
			w32(H+4, prev-H); w32(prev, H-prev); store_opnd(&ops[1],TYPL,E);
			CC_N=0; CC_V=0; CC_C=0; CC_Z=(r32(H)==0); break; }

		/* ---- arithmetic: ADD/SUB (2 & 3 operand) ---- */
		case 0x80: case 0xa0: case 0xc0: {	/* addb2/addw2/addl2 */
			int64_t a=sext64(ops[1].val,type), b=sext64(ops[0].val,type), r=a+b;
			store_opnd(&ops[1],type,(uint32_t)r); setNZ(sext((uint32_t)r,type));
			CC_V=(sext64((uint32_t)r,type)!=r); CC_C=((uint64_t)maskby(a,type)+(uint64_t)maskby(b,type))>>(8*tybytes(type)); break; }
		case 0x81: case 0xa1: case 0xc1: {	/* addb3/addw3/addl3 */
			int64_t a=sext64(ops[0].val,type), b=sext64(ops[1].val,type), r=a+b;
			store_opnd(&ops[2],type,(uint32_t)r); setNZ(sext((uint32_t)r,type));
			CC_V=(sext64((uint32_t)r,type)!=r); CC_C=((uint64_t)maskby(a,type)+(uint64_t)maskby(b,type))>>(8*tybytes(type)); break; }
		case 0x82: case 0xa2: case 0xc2: {	/* subb2/subw2/subl2 */
			int64_t a=sext64(ops[1].val,type), b=sext64(ops[0].val,type), r=a-b;
			store_opnd(&ops[1],type,(uint32_t)r); setNZ(sext((uint32_t)r,type));
			CC_V=(sext64((uint32_t)r,type)!=r); CC_C=(maskby(a,type)<maskby(b,type)); break; }
		case 0x83: case 0xa3: case 0xc3: {	/* subb3/subw3/subl3 */
			int64_t a=sext64(ops[1].val,type), b=sext64(ops[0].val,type), r=a-b;
			store_opnd(&ops[2],type,(uint32_t)r); setNZ(sext((uint32_t)r,type));
			CC_V=(sext64((uint32_t)r,type)!=r); CC_C=(maskby(a,type)<maskby(b,type)); break; }
		case 0xd8: {	/* adwc: dst = dst + src + C  (longword only) */
			int64_t a=sext64(ops[1].val,TYPL), b=sext64(ops[0].val,TYPL), c=CC_C?1:0, r=a+b+c;
			store_opnd(&ops[1],TYPL,(uint32_t)r); setNZ(sext((uint32_t)r,TYPL));
			CC_V=(sext64((uint32_t)r,TYPL)!=r);
			CC_C=((uint64_t)maskby(a,TYPL)+(uint64_t)maskby(b,TYPL)+(uint64_t)c)>>32; break; }
		case 0xd9: {	/* sbwc: dst = dst - src - C  (longword only) */
			int64_t a=sext64(ops[1].val,TYPL), b=sext64(ops[0].val,TYPL), c=CC_C?1:0, r=a-b-c;
			store_opnd(&ops[1],TYPL,(uint32_t)r); setNZ(sext((uint32_t)r,TYPL));
			CC_V=(sext64((uint32_t)r,TYPL)!=r);
			CC_C=((uint64_t)maskby(a,TYPL) < (uint64_t)maskby(b,TYPL)+(uint64_t)c); break; }

		/* ---- MUL/DIV (2 & 3 operand) ---- */
		case 0x84: case 0xa4: case 0xc4: {	/* mulb2/mulw2/mull2 */
			int64_t r=sext64(ops[1].val,type)*sext64(ops[0].val,type);
			store_opnd(&ops[1],type,(uint32_t)r); setNZ(sext((uint32_t)r,type)); CC_V=(sext64((uint32_t)r,type)!=r);CC_C=0; break; }
		case 0x85: case 0xa5: case 0xc5: {	/* mulb3/mulw3/mull3 */
			int64_t r=sext64(ops[0].val,type)*sext64(ops[1].val,type);
			store_opnd(&ops[2],type,(uint32_t)r); setNZ(sext((uint32_t)r,type)); CC_V=(sext64((uint32_t)r,type)!=r);CC_C=0; break; }
		case 0x86: case 0xa6: case 0xc6: {	/* divb2/divw2/divl2 */
			int32_t a=sext(ops[1].val,type), b=sext(ops[0].val,type), r;
			if(b==0){ if(raise_fault(8)) break; CC_V=1; break; }	/* divide by zero */
			if(b==-1 && a==(int32_t)0x80000000){			/* INT_MIN/-1: quotient
					 * unrepresentable -- would trap (SIGFPE) on the host, so guard
					 * it and set overflow the way the VAX does */
				store_opnd(&ops[1],type,(uint32_t)a); setNZ(a); CC_V=1; CC_C=0; break; }
			r=a/b;
			store_opnd(&ops[1],type,(uint32_t)r); setNZ(sext((uint32_t)r,type)); CC_V=0;CC_C=0; break; }
		case 0x87: case 0xa7: case 0xc7: {	/* divb3/divw3/divl3 */
			int32_t a=sext(ops[1].val,type), b=sext(ops[0].val,type), r;
			if(b==0){ if(raise_fault(8)) break; CC_V=1; break; }	/* divide by zero */
			if(b==-1 && a==(int32_t)0x80000000){
				store_opnd(&ops[2],type,(uint32_t)a); setNZ(a); CC_V=1; CC_C=0; break; }
			r=a/b;
			store_opnd(&ops[2],type,(uint32_t)r); setNZ(sext((uint32_t)r,type)); CC_V=0;CC_C=0; break; }

		/* ---- BIT logic ---- */
		case 0x88: case 0xa8: case 0xc8: {	/* bisb2/bisw2/bisl2 (OR) */
			uint32_t r=ops[1].val|ops[0].val; store_opnd(&ops[1],type,r); cc_logical(r,type); break; }
		case 0x89: case 0xa9: case 0xc9: {	/* bisb3/bisw3/bisl3 */
			uint32_t r=ops[0].val|ops[1].val; store_opnd(&ops[2],type,r); cc_logical(r,type); break; }
		case 0x8a: case 0xaa: case 0xca: {	/* bicb2/bicw2/bicl2 (AND NOT) */
			uint32_t r=ops[1].val & ~ops[0].val; store_opnd(&ops[1],type,r); cc_logical(r,type); break; }
		case 0x8b: case 0xab: case 0xcb: {	/* bicb3/bicw3/bicl3 */
			uint32_t r=ops[1].val & ~ops[0].val; store_opnd(&ops[2],type,r); cc_logical(r,type); break; }
		case 0x8c: case 0xac: case 0xcc: {	/* xorb2/xorw2/xorl2 */
			uint32_t r=ops[1].val^ops[0].val; store_opnd(&ops[1],type,r); cc_logical(r,type); break; }
		case 0x8d: case 0xad: case 0xcd: {	/* xorb3/xorw3/xorl3 */
			uint32_t r=ops[0].val^ops[1].val; store_opnd(&ops[2],type,r); cc_logical(r,type); break; }
		case 0x93: case 0xb3: case 0xd3: {	/* bitb/bitw/bitl (test AND) */
			uint32_t r=ops[1].val&ops[0].val; cc_logical(r,type); break; }

		/* ---- INC/DEC ---- */
		case 0x96: case 0xb6: case 0xd6: {	/* incb/incw/incl */
			int64_t a=sext64(ops[0].val,type), r=a+1;
			store_opnd(&ops[0],type,(uint32_t)r); setNZ(sext((uint32_t)r,type));
			CC_V=(sext64((uint32_t)r,type)!=r); CC_C=(maskby((uint32_t)r,type)==0); break; }
		case 0x97: case 0xb7: case 0xd7: {	/* decb/decw/decl */
			int64_t a=sext64(ops[0].val,type), r=a-1;
			store_opnd(&ops[0],type,(uint32_t)r); setNZ(sext((uint32_t)r,type));
			CC_V=(sext64((uint32_t)r,type)!=r); CC_C=(maskby(a,type)==0); break; }

		/* ---- TST / CMP / MNEG ---- */
		case 0x95: case 0xb5: case 0xd5:	/* tstb/tstw/tstl */
			setNZ(sext(ops[0].val,type)); CC_V=0;CC_C=0; break;
		case 0x91: case 0xb1: case 0xd1: {	/* cmpb/cmpw/cmpl */
			int32_t a=sext(ops[0].val,type), b=sext(ops[1].val,type);
			CC_N=(a<b); CC_Z=(a==b); CC_V=0; CC_C=(maskby(ops[0].val,type)<maskby(ops[1].val,type)); break; }
		case 0x8e: case 0xae: case 0xce: {	/* mnegb/mnegw/mnegl */
			int64_t r=-sext64(ops[0].val,type);
			store_opnd(&ops[1],type,(uint32_t)r); setNZ(sext((uint32_t)r,type));
			CC_V=(sext64((uint32_t)r,type)!=r); CC_C=(maskby((uint32_t)r,type)!=0); break; }
		case 0x92: case 0xb2: case 0xd2: {	/* mcomb/mcomw/mcoml */
			uint32_t r=~ops[0].val; store_opnd(&ops[1],type,r); cc_logical(r,type); break; }

		/* ---- extended multiply / divide ---- */
		case 0x7a: {	/* emul  mulr.rl, muld.rl, add.rl, prod.wq */
			int64_t p=(int64_t)(int32_t)ops[0].val*(int64_t)(int32_t)ops[1].val
				 + (int64_t)(int32_t)ops[2].val;
			store_opnd_q(&ops[3],(uint32_t)p,(uint32_t)(p>>32));
			CC_N=p<0;CC_Z=p==0;CC_V=0;CC_C=0; break; }
		case 0x7b: {	/* ediv  divr.rl, divd.rq, quo.wl, rem.wl */
			int64_t dvd=((int64_t)ops[1].val2<<32)|ops[1].val;
			int32_t dvr=(int32_t)ops[0].val;
			if(dvr==0){ if(raise_fault(8)) break;		/* div0 -> SIGFPE */
				CC_V=1; store_opnd(&ops[2],TYPL,0); store_opnd(&ops[3],TYPL,(uint32_t)dvd); break; }
			if(dvr==-1 && dvd==INT64_MIN){			/* would trap; quotient overflows */
				CC_V=1; store_opnd(&ops[2],TYPL,(uint32_t)dvd); store_opnd(&ops[3],TYPL,0);
				setNZ((int32_t)dvd); CC_C=0; break; }
			{ int64_t q=dvd/dvr, r=dvd%dvr;
			  CC_V=(q<-2147483648LL||q>2147483647LL);
			  store_opnd(&ops[2],TYPL,(uint32_t)q); store_opnd(&ops[3],TYPL,(uint32_t)r);
			  setNZ((int32_t)q); CC_C=0; } break; }

		/* ---- shift / rotate (EIS) ---- */
		case 0x78: {	/* ashl  count.rb, src.rl, dst.wl */
			int cnt=(int8_t)ops[0].val; int32_t s=ops[1].val; int32_t r;
			/* left shift through unsigned (shifting a negative signed value is UB);
			 * negative count is an arithmetic right shift, which signed >> already is */
			if(cnt>=0) r = (cnt>=32)?0:(int32_t)((uint32_t)s<<cnt); else r = (cnt<=-32)?(s<0?-1:0):(s>>(-cnt));
			store_opnd(&ops[2],TYPL,(uint32_t)r); setNZ(r);CC_V=0;CC_C=0; break; }
		case 0x79: {	/* ashq  count.rb, src.rq, dst.wq */
			int cnt=(int8_t)ops[0].val; int64_t s=((int64_t)ops[1].val2<<32)|ops[1].val; int64_t r;
			if(cnt>=0) r=(cnt>=64)?0:(int64_t)((uint64_t)s<<cnt); else r=(cnt<=-64)?(s<0?-1:0):(s>>(-cnt));
			store_opnd_q(&ops[2],(uint32_t)r,(uint32_t)(r>>32)); CC_N=r<0;CC_Z=r==0;CC_V=0;CC_C=0; break; }
		case 0x9c: {	/* rotl  count.rb, src.rl, dst.wl (rotate, count mod 32) */
			int n=(((int8_t)ops[0].val)%32+32)%32; uint32_t s=ops[1].val;
			uint32_t r = n ? ((s<<n)|(s>>(32-n))) : s;
			store_opnd(&ops[2],TYPL,r); setNZ((int32_t)r);CC_V=0;CC_C=0; break; }

		/* ---- branches (conditional, byte displacement in ops[0]) ---- */
		case 0x12: BRANCH(!CC_Z, ops[0].addr); break;			/* bneq */
		case 0x13: BRANCH(CC_Z, ops[0].addr); break;			/* beql */
		case 0x14: BRANCH(!(CC_N||CC_Z), ops[0].addr); break;		/* bgtr */
		case 0x15: BRANCH(CC_N||CC_Z, ops[0].addr); break;		/* bleq */
		case 0x18: BRANCH(!CC_N, ops[0].addr); break;			/* bgeq */
		case 0x19: BRANCH(CC_N, ops[0].addr); break;			/* blss */
		case 0x1a: BRANCH(!(CC_C||CC_Z), ops[0].addr); break;		/* bgtru */
		case 0x1b: BRANCH(CC_C||CC_Z, ops[0].addr); break;		/* blequ */
		case 0x1c: BRANCH(!CC_V, ops[0].addr); break;			/* bvc */
		case 0x1d: BRANCH(CC_V, ops[0].addr); break;			/* bvs */
		case 0x1e: BRANCH(!CC_C, ops[0].addr); break;			/* bgequ/bcc */
		case 0x1f: BRANCH(CC_C, ops[0].addr); break;			/* blssu/bcs */

		case 0x11: R[PC]=ops[0].addr; break;				/* brb */
		case 0x31: R[PC]=ops[0].addr; break;				/* brw */
		case 0x17: R[PC]=ops[0].addr; break;				/* jmp */

		/* ---- add-compare-branch (integer)  limit,add,index.m,disp.bw ---- */
		case 0x9d: case 0x3d: case 0xf1: {	/* acbb/acbw/acbl */
			int t = op==0x9d?TYPB : op==0x3d?TYPW : TYPL;
			int32_t limit=sext(ops[0].val,t), add=sext(ops[1].val,t);
			int32_t idx=sext(ops[2].val,t)+add;
			store_opnd(&ops[2],t,(uint32_t)idx); setNZ(sext((uint32_t)idx,t)); CC_V=0;
			BRANCH(add>=0 ? idx<=limit : idx>=limit, ops[3].addr); break; }

		/* ---- loop / add-compare-branch ---- */
		case 0xf4: {	/* sobgeq  index.ml, disp.bb */
			int32_t x=(int32_t)ops[0].val - 1; store_opnd(&ops[0],TYPL,(uint32_t)x);
			BRANCH(x>=0, ops[1].addr); break; }
		case 0xf5: {	/* sobgtr */
			int32_t x=(int32_t)ops[0].val - 1; store_opnd(&ops[0],TYPL,(uint32_t)x);
			BRANCH(x>0, ops[1].addr); break; }
		case 0xf2: {	/* aoblss  limit.rl, index.ml, disp.bb */
			int32_t x=(int32_t)ops[1].val + 1; store_opnd(&ops[1],TYPL,(uint32_t)x);
			BRANCH(x<(int32_t)ops[0].val, ops[2].addr); break; }
		case 0xf3: {	/* aobleq */
			int32_t x=(int32_t)ops[1].val + 1; store_opnd(&ops[1],TYPL,(uint32_t)x);
			BRANCH(x<=(int32_t)ops[0].val, ops[2].addr); break; }

		/* ---- bit tests / branch on bit (field base may be a register) ---- */
		case 0xe0: case 0xe1: {	/* bbs/bbc  pos.rl, base.vb, disp.bb */
			int bit=field_bit(&ops[1], ops[0].val);
			BRANCH(op==0xe0?bit:!bit, ops[2].addr); break; }
		case 0xe2: case 0xe3: case 0xe4: case 0xe5: {	/* bbss/bbcs/bbsc/bbcc */
			uint32_t pos=ops[0].val; int bit=field_bit(&ops[1],pos);
			/* e2 bbss, e3 bbcs SET the bit; e4 bbsc, e5 bbcc CLEAR it */
			field_setbit(&ops[1], pos, (op==0xe2||op==0xe3)?1:0);
			BRANCH((op==0xe2||op==0xe4)?bit:!bit, ops[2].addr); break; }
		case 0xe6: case 0xe7: {	/* bbssi/bbcci (interlocked) -> same as bbss/bbcc */
			uint32_t pos=ops[0].val; int bit=field_bit(&ops[1],pos);
			field_setbit(&ops[1], pos, op==0xe6?1:0);
			BRANCH(op==0xe6?bit:!bit, ops[2].addr); break; }
		case 0xe8: case 0xe9: {	/* blbs/blbc  src.rl, disp.bb */
			int bit=ops[0].val&1; BRANCH(op==0xe8?bit:!bit, ops[1].addr); break; }

		/* ---- subroutine (jsb/bsb/rsb) ---- */
		case 0x16: R[SP]-=4; w32(R[SP],R[PC]); R[PC]=ops[0].addr; break;	/* jsb */
		case 0x10: R[SP]-=4; w32(R[SP],R[PC]); R[PC]=ops[0].addr; break;	/* bsbb */
		case 0x30: R[SP]-=4; w32(R[SP],R[PC]); R[PC]=ops[0].addr; break;	/* bsbw */
		case 0x05: R[PC]=r32(R[SP]); R[SP]+=4; break;			/* rsb */

		/* ---- procedure call / return ---- */
		case 0xfb: {	/* calls  numarg.rl, dst.ab */
			uint32_t n=ops[0].val, dst=ops[1].addr, i2;
			uint32_t arglist;
			/* push argument count word, forming the arg list on the stack */
			R[SP]-=4; w32(R[SP], n);
			arglist=R[SP];
			(void)i2;
			do_call(dst, arglist, 1, n);
			break; }
		case 0xfa: {	/* callg  arglist.ab, dst.ab */
			do_call(ops[1].addr, ops[0].addr, 0, 0);
			break; }
		case 0x04:	/* ret */
			do_ret();
			break;

		/* ---- chmk (syscall) ---- */
		case 0xbc: {	/* chmk  code.rw */
			ChmkPC = opc_pc;
			do_syscall(ops[0].val, R[AP]+4);
			break; }

		/* ---- case ---- */
		case 0x8f: case 0xaf: case 0xcf: {	/* caseb/casew/casel */
			int32_t sel=sext(ops[0].val,type), base=sext(ops[1].val,type), limit=(int32_t)maskby(ops[2].val,type);
			uint32_t tabbase=R[PC];		/* table of words follows */
			uint32_t idx=(uint32_t)(sel-base);
			if(idx<=(uint32_t)limit){
				int16_t d=(int16_t)r16(tabbase+2*idx);
				R[PC]=tabbase+d;
			} else {
				R[PC]=tabbase+2*(limit+1);	/* fall through past table */
			}
			break; }

		/* ---- pushr / popr (register save/restore, used all over libc) ---- */
		case 0xbb: {	/* pushr  mask.rw */
			uint32_t mask=ops[0].val, k;
			for(k=16;k-- >0;) if(mask&(1u<<k)){ R[SP]-=4; w32(R[SP],R[k]); }
			break; }
		case 0xba: {	/* popr  mask.rw */
			uint32_t mask=ops[0].val, k;
			for(k=0;k<16;k++) if(mask&(1u<<k)){ R[k]=r32(R[SP]); R[SP]+=4; }
			break; }

		/* ---- block move / compare (character strings) ---- */
		case 0x28: {	/* movc3  len.rw, src.ab, dst.ab */
			/* completion regs (VAX spec, relied on by doprnt which
			 * comments "movcx gobbles registers"): r0=0, r1=src+len,
			 * r2=0, r3=dst+len, r4=0, r5=0.  Getting r1/r3/r5 wrong here
			 * fed doprnt's %f layout a garbage dest pointer.
			 * The spec also guarantees OVERLAP is handled (the result is
			 * as if the source were read in full first) -- NetBSD's libc
			 * memmove is just chunked movc3 on that guarantee.  A naive
			 * forward loop propagated the first byte when dst>src, which
			 * corrupted bzip2's move-to-front list: every decompression
			 * whose MTF stream moved a symbol up by >=2 produced wrong
			 * bytes ("abc" round-tripped as "aac"). */
			uint32_t len=ops[0].val&0xffff, src=ops[1].addr, dst=ops[2].addr, k;
			if(dst>src && dst<src+len)
				for(k=len;k-- > 0;) wb(dst+k, rb(src+k));
			else
				for(k=0;k<len;k++) wb(dst+k, rb(src+k));
			R[0]=0; R[1]=src+len; R[2]=0; R[3]=dst+len; R[4]=0; R[5]=0;
			CC_N=0;CC_Z=1;CC_V=0;CC_C=0; break; }
		case 0x2c: {	/* movc5  len.rw,src.ab,fill.rb,dstlen.rw,dst.ab */
			/* completion: r0=MAX(slen-dlen,0), r1=src+MIN(slen,dlen),
			 * r2=0, r3=dst+dlen, r4=0, r5=0.  Same overlap guarantee as
			 * movc3 for the moved portion. */
			uint32_t slen=ops[0].val&0xffff, src=ops[1].addr, fill=ops[2].val&0xff,
				dlen=ops[3].val&0xffff, dst=ops[4].addr, k;
			if(dst>src && dst<src+slen)
				for(k=dlen;k-- > 0;) wb(dst+k, k<slen?rb(src+k):fill);
			else
				for(k=0;k<dlen;k++) wb(dst+k, k<slen?rb(src+k):fill);
			R[0]=slen>dlen?slen-dlen:0; R[1]=src+(slen<dlen?slen:dlen);
			R[2]=0; R[3]=dst+dlen; R[4]=0; R[5]=0;
			CC_N=0;CC_Z=(slen==dlen);CC_V=0;CC_C=(slen<dlen); break; }
		case 0x29: {	/* cmpc3  len.rw, src1.ab, src2.ab */
			uint32_t len=ops[0].val&0xffff, s1=ops[1].addr, s2=ops[2].addr, k;
			int d=0;
			for(k=0;k<len;k++){ int c1=rb(s1+k),c2=rb(s2+k); if(c1!=c2){ d=c1-c2; break; } }
			CC_N=d<0;CC_Z=d==0;CC_V=0;CC_C=0;
			R[0]=len-k; R[1]=s1+k; R[2]=len-k; R[3]=s2+k; break; }
		case 0x2e: {	/* movtc  srclen.rw,src.ab,fill.rb,tbl.ab,dstlen.rw,dst.ab */
			/* translate each source byte through the 256-entry table, move to
			 * dst; if dst longer, pad with fill; if shorter, truncate. Like
			 * movc5 but table-translated; same completion-register spec. */
			uint32_t slen=ops[0].val&0xffff, src=ops[1].addr, fill=ops[2].val&0xff,
				tbl=ops[3].addr, dlen=ops[4].val&0xffff, dst=ops[5].addr, k;
			for(k=0;k<dlen;k++) wb(dst+k, k<slen ? rb(tbl+rb(src+k)) : fill);
			R[0]=slen>dlen?slen-dlen:0; R[1]=src+(slen<dlen?slen:dlen);
			R[2]=0; R[3]=tbl; R[4]=0; R[5]=dst+dlen;
			CC_N=0;CC_Z=(slen==dlen);CC_V=0;CC_C=(slen<dlen); break; }
		case 0x2f: {	/* movtuc srclen.rw,src.ab,esc.rb,tbl.ab,dstlen.rw,dst.ab */
			/* translate source through the table to dst, stopping when the
			 * source or dest is exhausted OR a translated byte equals esc
			 * (that byte is NOT stored). Used by grep's fast character scan. */
			uint32_t slen=ops[0].val&0xffff, src=ops[1].addr, esc=ops[2].val&0xff,
				tbl=ops[3].addr, dlen=ops[4].val&0xffff, dst=ops[5].addr, i=0, j=0;
			int escaped=0;
			while(i<slen && j<dlen){
				unsigned t = rb(tbl + rb(src+i));
				if(t==esc){ escaped=1; break; }
				wb(dst+j, t); i++; j++;
			}
			R[0]=slen-i; R[1]=src+i; R[2]=0; R[3]=tbl; R[4]=0; R[5]=dst+j;
			CC_N=0; CC_Z=(R[0]==0); CC_V=escaped; CC_C=0; break; }
		case 0x3a: {	/* locc  char.rb, len.rw, addr.ab -- find char */
			uint32_t ch=ops[0].val&0xff, len=ops[1].val&0xffff, a=ops[2].addr, k;
			for(k=0;k<len;k++) if(rb(a+k)==ch) break;
			CC_Z=(k==len); R[0]=len-k; R[1]=a+k; break; }
		case 0x3b: {	/* skpc  char.rb, len.rw, addr.ab -- skip char */
			uint32_t ch=ops[0].val&0xff, len=ops[1].val&0xffff, a=ops[2].addr, k;
			for(k=0;k<len;k++) if(rb(a+k)!=ch) break;
			CC_Z=(k==len); R[0]=len-k; R[1]=a+k; break; }
		case 0x2a: case 0x2b: {	/* scanc/spanc  len.rw,addr.ab,tbl.ab,mask.rb */
			uint32_t len=ops[0].val&0xffff, a=ops[1].addr, tbl=ops[2].addr, mask=ops[3].val&0xff, k;
			int want = (op==0x2a);	/* scanc: stop when (tbl[c]&mask)!=0; spanc: when ==0 */
			for(k=0;k<len;k++){ int hit=(rb(tbl+rb(a+k))&mask)!=0; if(hit==want) break; }
			CC_N=0; CC_Z=(k==len); CC_V=0; CC_C=0;
			R[0]=len-k; R[1]=a+k; R[2]=0; R[3]=tbl; break; }
		case 0x2d: {	/* cmpc5  len1.rw,src1.ab,fill.rb,len2.rw,src2.ab */
			uint32_t l1=ops[0].val&0xffff, s1=ops[1].addr, fill=ops[2].val&0xff,
				l2=ops[3].val&0xffff, s2=ops[4].addr, k, mx=l1>l2?l1:l2; int d=0;
			for(k=0;k<mx;k++){ int c1=k<l1?rb(s1+k):fill, c2=k<l2?rb(s2+k):fill; if(c1!=c2){ d=c1-c2; break; } }
			CC_N=d<0;CC_Z=d==0;CC_V=0;CC_C=0;
			R[0]=k<l1?l1-k:0; R[1]=s1+(k<l1?k:l1); R[2]=k<l2?l2-k:0; R[3]=s2+(k<l2?k:l2); break; }
		case 0x39: {	/* matchc  objlen.rw,obj.ab,srclen.rw,src.ab -- find substring */
			uint32_t ol=ops[0].val&0xffff, ob=ops[1].addr, sl=ops[2].val&0xffff, sb=ops[3].addr, i, j;
			int found=0;
			if(ol==0){ found=1; i=0; }			/* empty object matches at start */
			else for(i=0;i+ol<=sl;i++){ for(j=0;j<ol && rb(sb+i+j)==rb(ob+j);j++); if(j==ol){ found=1; break; } }
			CC_N=0; CC_Z=found; CC_V=0; CC_C=0;
			if(found){ R[0]=0; R[1]=ob+ol; R[2]=sl-(i+ol); R[3]=sb+i+ol; }
			else { R[0]=ol; R[1]=ob; R[2]=0; R[3]=sb+sl; }
			break; }

		/* ---- bit field extract/insert (used by struct bitfields, ffs) ---- */
		/* VAX variable bit-field size is 0..32 (a byte operand); a size of 32
		 * means the whole longword.  Masking with 0x1f wrongly folds 32 -> 0,
		 * so every "extract a full 32-bit field" (which pcc emits for a plain
		 * (unsigned) cast as `extzv $0,$32`) returned 0.  Keep the byte value,
		 * clamp to 32, and skip sign-extension when size==32 (v already fills
		 * the longword, and 1u<<32 would be UB). */
		case 0xee: case 0xef: {	/* extv/extzv  pos.rl,size.rb,base.vb,dst.wl */
			int32_t pos=(int32_t)ops[0].val; int size=ops[1].val&0xff; if(size>32) size=32;
			uint32_t v=size?field_extract(&ops[2],pos,size):0;
			if(op==0xee && size && size<32 && (v&(1u<<(size-1)))) v |= ~((1u<<size)-1); /* sign-extend extv */
			{ static int bfdbg=-1;	/* APSIM_BFDBG: log every extract -- this is how
						 * the bzip2 movc3 bug was cornered (proving the
						 * bit reader innocent byte by byte) */
			  if(bfdbg<0) bfdbg=!!getenv("APSIM_BFDBG");
			  if(bfdbg)
				fprintf(stderr,"[extzv pc=%08x pos=%d size=%d %s%x base=%08x -> %08x]\n",
					opc_pc, pos, size, ops[2].isreg?"r":"m",
					ops[2].isreg?(uint32_t)ops[2].reg:ops[2].addr,
					ops[2].isreg?R[ops[2].reg]:r32(ops[2].addr), v); }
			store_opnd(&ops[3],TYPL,v); setNZ((int32_t)v); CC_V=0;CC_C=0; break; }
		case 0xf0: {	/* insv  src.rl,pos.rl,size.rb,base.vb */
			int32_t pos=(int32_t)ops[1].val; int size=ops[2].val&0xff; if(size>32) size=32;
			uint32_t src=ops[0].val; int k;
			for(k=0;k<size;k++) field_setbit(&ops[3], (uint32_t)(pos+k), (src>>k)&1);
			break; }
		case 0xec: case 0xed: {	/* cmpv/cmpzv  pos.rl,size.rb,base.vb,src.rl */
			int32_t pos=(int32_t)ops[0].val; int size=ops[1].val&0xff; if(size>32) size=32;
			uint32_t f=size?field_extract(&ops[2],pos,size):0;
			if(op==0xec && size && size<32 && (f&(1u<<(size-1)))) f|=~((1u<<size)-1); /* sign-extend cmpv */
			{ int32_t fv=(int32_t)f, sv=(int32_t)ops[3].val;
			  CC_N=fv<sv; CC_Z=fv==sv; CC_V=0; CC_C=((uint32_t)fv<(uint32_t)sv); } break; }
		case 0x58: {	/* adawi  src.rw, dst.mw -- (interlocked) add word */
			int32_t a=(int16_t)ops[1].val, b=(int16_t)ops[0].val, r=a+b;
			store_opnd(&ops[1],TYPW,(uint32_t)r); setNZ((int16_t)r);
			CC_V=((int16_t)r!=r); CC_C=(((uint32_t)(a&0xffff)+(uint32_t)(b&0xffff))>>16)&1; break; }
		case 0xea: case 0xeb: {	/* ffs/ffc  startpos.rl,size.rb,base.vb,findpos.wl */
			int32_t pos=(int32_t)ops[0].val; int size=ops[1].val&0xff; if(size>32) size=32;
			int k, found=-1, want=(op==0xea)?1:0;
			for(k=0;k<size;k++) if(field_bit(&ops[2],(uint32_t)(pos+k))==want){ found=pos+k; break; }
			if(found>=0){ store_opnd(&ops[3],TYPL,found); CC_Z=0; }
			else { store_opnd(&ops[3],TYPL,pos+size); CC_Z=1; }
			CC_N=0;CC_V=0;CC_C=0; break; }

		/* ---- packed decimal / editpc (printf number formatting) ---- */
		case 0xf9:	/* cvtlp  src.rl, len.rw, dst.ab */
			cvtlp((int32_t)ops[0].val, ops[1].val&0xffff, ops[2].addr); break;
		case 0x38:	/* editpc  len.rw, src.ab, pattern.ab, dst.ab */
			editpc(ops[0].val&0xffff, ops[1].addr, ops[2].addr, ops[3].addr); break;
		case 0x34: {	/* movp  len.rw, src.ab, dst.ab */
			int len=ops[0].val&0xffff, nb=len/2+1, k;
			for(k=0;k<nb;k++) wb(ops[2].addr+k, rb(ops[1].addr+k));
			CC_N=packed_sign_neg(ops[1].addr,len); CC_V=0;CC_C=0;
			{ int z=1,j; for(j=0;j<len;j++) if(packed_digit(ops[1].addr,len,j)) z=0; CC_Z=z; CC_N&=!z; }
			break; }
		case 0x36: {	/* cvtpl  len.rw, src.ab, dst.wl */
			int len=ops[0].val&0xffff, k; int64_t v=0;
			for(k=0;k<len;k++) v=v*10+packed_digit(ops[1].addr,len,k);
			if(packed_sign_neg(ops[1].addr,len)) v=-v;
			store_opnd(&ops[2],TYPL,(uint32_t)v); setNZ((int32_t)v);CC_V=0;CC_C=0; break; }
		case 0x20: {	/* addp4  len1,src1,len2,dst (dst += src1) */
			int l2=ops[2].val&0xffff;
			cvtlp(packed_to_i64(ops[1].addr,ops[0].val&0xffff)+packed_to_i64(ops[3].addr,l2), l2, ops[3].addr); break; }
		case 0x22: {	/* subp4  len1,src1,len2,dst (dst -= src1) */
			int l2=ops[2].val&0xffff;
			cvtlp(packed_to_i64(ops[3].addr,l2)-packed_to_i64(ops[1].addr,ops[0].val&0xffff), l2, ops[3].addr); break; }
		case 0x21: {	/* addp6  l1,src1,l2,src2,l3,dst (dst = src1+src2) */
			cvtlp(packed_to_i64(ops[1].addr,ops[0].val&0xffff)+packed_to_i64(ops[3].addr,ops[2].val&0xffff), ops[4].val&0xffff, ops[5].addr); break; }
		case 0x23: {	/* subp6  l1,src1,l2,src2,l3,dst (dst = src2-src1) */
			cvtlp(packed_to_i64(ops[3].addr,ops[2].val&0xffff)-packed_to_i64(ops[1].addr,ops[0].val&0xffff), ops[4].val&0xffff, ops[5].addr); break; }
		case 0x25: {	/* mulp  l1,src1,l2,src2,l3,dst (dst = src1*src2) */
			cvtlp(packed_to_i64(ops[1].addr,ops[0].val&0xffff)*packed_to_i64(ops[3].addr,ops[2].val&0xffff), ops[4].val&0xffff, ops[5].addr); break; }
		case 0x27: {	/* divp  l1,src1,l2,src2,l3,dst (dst = src2/src1) */
			int64_t d=packed_to_i64(ops[1].addr,ops[0].val&0xffff);
			if(d==0){ if(raise_fault(8)) break; CC_V=1; break; }	/* div0 -> SIGFPE / V */
			cvtlp(packed_to_i64(ops[3].addr,ops[2].val&0xffff)/d, ops[4].val&0xffff, ops[5].addr); break; }
		case 0x35: {	/* cmpp3  len,src1,src2 */
			int len=ops[0].val&0xffff; int64_t a=packed_to_i64(ops[1].addr,len), b2=packed_to_i64(ops[2].addr,len);
			CC_N=a<b2; CC_Z=a==b2; CC_V=0; CC_C=0; break; }
		case 0x37: {	/* cmpp4  len1,src1,len2,src2 */
			int64_t a=packed_to_i64(ops[1].addr,ops[0].val&0xffff), b2=packed_to_i64(ops[3].addr,ops[2].val&0xffff);
			CC_N=a<b2; CC_Z=a==b2; CC_V=0; CC_C=0; break; }
		case 0x08: {	/* cvtps  srclen,src(packed),dstlen,dst(leading separate) */
			int sl=ops[0].val&0xffff, dl=ops[2].val&0xffff, k;
			int64_t v=packed_to_i64(ops[1].addr,sl), a=v<0?-v:v; uint32_t dst=ops[3].addr;
			wb(dst, v<0?'-':'+');			/* separate leading sign byte */
			for(k=dl-1;k>=0;k--){ wb(dst+1+k,'0'+(int)(a%10)); a/=10; }
			CC_N=v<0; CC_Z=(v==0); CC_V=(a!=0); CC_C=0; if(v==0)CC_N=0; break; }
		case 0x09: {	/* cvtsp  srclen,src(leading separate),dstlen,dst(packed) */
			int sl=ops[0].val&0xffff, dl=ops[2].val&0xffff, k; int64_t v=0;
			uint32_t src=ops[1].addr; int neg=(rb(src)=='-');
			for(k=0;k<sl;k++){ int c=rb(src+1+k); if(c>='0'&&c<='9') v=v*10+(c-'0'); }
			cvtlp(neg?-v:v, dl, ops[3].addr); break; }
		case 0x24: {	/* cvtpt  srclen,src(packed),tbl,dstlen,dst(trailing) */
			int sl=ops[0].val&0xffff, dl=ops[3].val&0xffff, k;
			uint32_t src=ops[1].addr, tbl=ops[2].addr, dst=ops[4].addr;
			int signnib=rb(src+sl/2)&0xf;
			for(k=0;k<dl;k++){ int dig=(k<dl-sl)?0:packed_digit(src,sl,k-(dl-sl));
				if(k==dl-1) wb(dst+k, rb(tbl + ((dig<<4)|signnib)));   /* sign overpunched via table */
				else wb(dst+k, '0'+dig); }
			{ int64_t v=packed_to_i64(src,sl); CC_N=v<0;CC_Z=(v==0);CC_V=0;CC_C=0; } break; }
		case 0x26: {	/* cvttp  srclen,src(trailing),tbl,dstlen,dst(packed) */
			int sl=ops[0].val&0xffff, dl=ops[3].val&0xffff, k; int64_t v=0;
			uint32_t src=ops[1].addr, tbl=ops[2].addr; int neg=0;
			for(k=0;k<sl;k++){ int c=rb(src+k);
				if(k==sl-1){ int t=rb(tbl+c); v=v*10+(t&0xf); neg=((t&0xf0)==0xd0); }  /* last: digit+sign via table */
				else v=v*10+((c-'0')&0xf); }
			cvtlp(neg?-v:v, dl, ops[4].addr); break; }
		case 0x0b: {	/* crc  tbl.ab, inicrc.rl, strlen.rw, stream.ab */
			uint32_t crc=ops[1].val, tbl=ops[0].addr, len=ops[2].val&0xffff, s=ops[3].addr, i;
			for(i=0;i<len;i++){ crc ^= rb(s+i);
				crc = (crc>>4) ^ r32(tbl + ((crc&0xf)<<2));
				crc = (crc>>4) ^ r32(tbl + ((crc&0xf)<<2)); }
			R[0]=crc; setNZ((int32_t)crc); CC_V=0; CC_C=0; R[1]=0; R[2]=0; R[3]=s+len; break; }
		case 0xf8: {	/* ashp  cnt.rb,srclen.rw,src.ab,round.rb,dstlen.rw,dst.ab */
			int cnt=(int8_t)ops[0].val, sl=ops[1].val&0xffff, round=ops[3].val&0xf,
			    dl=ops[4].val&0xffff, k; int64_t v=0;
			for(k=0;k<sl;k++) v=v*10+packed_digit(ops[2].addr,sl,k);
			if(packed_sign_neg(ops[2].addr,sl)) v=-v;
			if(cnt>=0){ while(cnt--) v*=10; }
			else { int c=-cnt; int64_t av=v<0?-v:v; int lastdrop=0;
				while(c--){ lastdrop=av%10; av/=10; }
				if(round && lastdrop>=5) av++;		/* round-half-up */
				v = v<0? -av: av; }
			cvtlp(v, dl, ops[5].addr); break; }

		/* ---- misc used by libc ---- */
		case 0xb8: {	/* bispsw src.rw -- OR into the PSW; we model the CC bits
				 * (0..3); the trap-enable bits (4..7) are accepted but not
				 * modeled.  libc's wait3 uses `bispsw $0xf` as its marker. */
			int v=ops[0].val&0xffff;
			if(v&1)CC_C=1; if(v&2)CC_V=1; if(v&4)CC_Z=1; if(v&8)CC_N=1; break; }
		case 0xb9: {	/* bicpsw src.rw -- clear PSW bits (AND ~) */
			int v=ops[0].val&0xffff;
			if(v&1)CC_C=0; if(v&2)CC_V=0; if(v&4)CC_Z=0; if(v&8)CC_N=0; break; }
		case 0xdc: {	/* movpsl -- rarely; give a plausible PSL */
			uint32_t psl=(CC_N<<3)|(CC_Z<<2)|(CC_V<<1)|CC_C;
			store_opnd(&ops[0],TYPL,psl); break; }

		default:
			/* floating-point ops routed to fp_op if recognized there */
			if(fp_dispatch(op, ops, type)) break;
			if(raise_fault(4)){ R[PC]=opc_pc; break; }	/* -> SIGILL (else gap stays visible) */
			die("unimplemented opcode 0x%02x %s (pc=0x%08x)", op, od->name, opc_pc);
		}
		if(TraceStep){ TraceStep=0; Pending[5]=1; SigRaised=1; GSI[5].code=2; }	/* PT_STEP: SIGTRAP, si_code TRAP_TRACE
					 * after exactly one instruction -> trace-stop */
	}
}
