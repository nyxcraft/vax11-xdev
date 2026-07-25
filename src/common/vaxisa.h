/*
 * vaxisa.h -- the VAX-11 instruction operand-signature model, shared by das
 * (disassembler) and apsim (user-mode simulator).
 *
 * This is the generic, OS-independent layer of the toolchain's VAX tooling:
 * the opcode -> (mnemonic, operand count, per-operand access-class + data-type)
 * table, built directly from the assembler's own as/instrs so it is guaranteed
 * to agree byte-for-byte with what this project's `as' accepts and emits.
 * Nothing here knows about a.out, BSD, relocations, or reassembly -- those live
 * in the per-tool / per-target layers above.  Keeping this one file the single
 * source of the ISA model is what lets one das/apsim serve every toolchain that
 * targets the same architecture, rather than a fork per release.
 *
 * Header-only and all-static on purpose: das and apsim are each single
 * translation units, so each gets its own private copy of the table with no
 * link-time coupling.  It #includes "instrs" (resolved via -Ias), exactly as
 * aspseudo.c does, since instrs' entries are comma-terminated array elements.
 */
#ifndef VAXISA_H
#define VAXISA_H

/* operand access classes (as/as.h's own encoding: bit 3 upward) */
#define ACCR	(1<<3)		/* read    */
#define ACCW	(2<<3)		/* write   */
#define ACCB	(4<<3)		/* branch  */
#define ACCA	(8<<3)		/* address */
#define ACCM	(ACCR|ACCW)			/* modify */
#define ACCI	(ACCB|ACCR)			/* branch+read */
/* A MODIFIER, not a class: OR'd onto the read class of a variable-bit-field
 * BASE operand (the ".vb" in `extv pos.rl,size.rb,base.vb,dst.wl`).  The VAX
 * gives fields their own access type, whose distinguishing rule is that a SHORT
 * LITERAL is reserved there -- a literal is a value, and a field needs a place.
 * as/instrs has no such class (it is byte-faithful to the 1981 tape and shared
 * with the assembler), so the distinction is added here, in the shared model,
 * where das and apsim can see it.
 *
 * Deliberately a high bit outside the 0x78 access field rather than a fifth
 * class: das masks the access bits with a literal 0x78 and switches on the
 * result, so a new class value would fall through every arm of it.  As a
 * modifier the operand still reads as ACCR to anything that does not look for
 * the flag, and das is unaffected. */
#define ACCV	(16<<3)				/* + read: field base */
#define ACCESSMASK (ACCA|ACCR|ACCW|ACCB|ACCV)	/* mask off the access bits */

/* operand data types; TYPMASK isolates them from the access bits */
#define TYPMASK	7
#define TYPB	0	/* byte      */
#define TYPW	1	/* word      */
#define TYPL	2	/* long      */
#define TYPQ	3	/* quad      */
#define TYPF	4	/* F_floating */
#define TYPD	5	/* D_floating */
#define TYPG	6	/* G_floating (0xFD escape; 8 bytes) */
#define TYPH	7	/* H_floating (0xFD escape; 16 bytes) */

/* size in bytes of each data type (F=4, D/G=8, H=16) */
static int tybytes(int ty){ static int n[8]={1,2,4,8,4,8,8,16}; return n[ty&7]; }

/* instrs' entries are comma-terminated array-initializer elements (matching how
 * aspseudo.c includes the same file into instab[]); build a raw array the same
 * way, then fold it into Optab[] by opcode byte.  Several mnemonics share one
 * byte (clrl/clrq, movad/movaq -- machine-indistinguishable); the first line
 * for that byte wins. */
struct rawop { char *name; int opcode, nargs, a[6]; };
#define OP(name,opcode,nargs,a1,a2,a3,a4,a5,a6) {name,opcode,nargs,{a1,a2,a3,a4,a5,a6}}
static struct rawop Rawops[] = {
#include "instrs"
#include "instrs.esc"	/* G/H (0xFD escape); opcodes 0x140..0x1ff -> Optab[0x100|byte] */
};
#undef OP

/* Optab is indexed 0x000-0x0ff by opcode byte, 0x100-0x1ff for the 0xFD (ESCD)
 * 2-byte escape opcodes (G/H_floating, octaword), and 0x200-0x2ff for the 0xFF
 * (ESCF) 2-byte escape opcodes (bugw/bugl) -- the same 0x100|byte / 0x200|byte
 * encoding das/apsim use. */
struct opdef { char *name; int nargs; unsigned char argt[6]; int seen; };
static struct opdef Optab[768];

static void initoptab(void)
{
	int i, k, n = sizeof Rawops / sizeof Rawops[0];
	for(i=0;i<n;i++){
		int oc = Rawops[i].opcode;
		if(oc<0 || oc>767 || Optab[oc].seen) continue;
		Optab[oc].name = Rawops[i].name;
		Optab[oc].nargs = Rawops[i].nargs;
		for(k=0;k<6;k++) Optab[oc].argt[k] = Rawops[i].a[k];
		Optab[oc].seen = 1;
	}
	/*
	 * Fix a transcription typo carried verbatim from the 1981 as/instrs
	 * table: mnegw (0xae) declares its destination ACCW+TYPL instead of
	 * ACCW+TYPW.  The bug is benign for as/das (the operand type never
	 * affects assembled bytes or the disassembled form -- the VAX scales an
	 * indexed operand by the instruction's inherent operand size at run
	 * time, not from any encoded field), so as/instrs is left byte-faithful
	 * to the tape.  But a *simulator* uses this type as the index scale, and
	 * TYPL makes "mnegw $1,base[rx]" stride by 4 instead of 2 -- which walks
	 * off the end of a word array (e.g. rogue's curses init) and corrupts
	 * whatever follows.  Correcting it here (in the shared table, not in
	 * as/instrs) is verified output-neutral for das by das/sweep.sh: mnegw's
	 * destination is a write operand and can never be an immediate, the only
	 * operand shape whose byte width the disassembler derives from this type.
	 */
	Optab[0xae].argt[1] = (Optab[0xae].argt[1] & ACCESSMASK) | TYPW;

	/*
	 * Two more as/instrs transcription errors, corrected here for the same
	 * reason and by the same (as/das-output-neutral) argument as mnegw:
	 *
	 *  cvtbf (0x4c): its F_floating destination is declared ACCW+TYPB (byte)
	 *  instead of ACCW+TYPF -- so a simulator strides an indexed/autoincrement
	 *  destination by 1 instead of 4 ("cvtbf $2,(r1)+" must bump r1 by 4, the
	 *  size it writes).  Compare cvtbd (0x6c) which is correctly ACCW+TYPD.
	 *
	 *  divd3 (0x67): its quotient is declared ACCR (read) instead of ACCW
	 *  (write) -- every other divN3 (divb3/divf3/divl3/divw3) writes it.  A
	 *  read class makes the decoder dereference the write-only destination
	 *  (and wrongly accept a literal there); ACCW computes an address without
	 *  the spurious read.
	 *
	 * Both are output-neutral for das (a write operand is never an immediate,
	 * the only shape whose byte width the disassembler takes from this field),
	 * so as/instrs stays byte-faithful to the tape.
	 */
	Optab[0x4c].argt[1] = (Optab[0x4c].argt[1] & ACCESSMASK) | TYPF;
	Optab[0x67].argt[2] = (Optab[0x67].argt[2] & TYPMASK) | ACCW;

	/*
	 * Mark the variable-bit-field BASE operands.  as/instrs spells them
	 * ACCR+TYPB -- an ordinary byte read -- which is close enough for the
	 * assembler and the disassembler but loses the one rule that makes the
	 * field access type its own: a short literal is reserved there.
	 *
	 *   0xe0-0xe7  bbs bbc bbss bbcs bbsc bbcc bbssi bbcci   arg 1
	 *   0xea-0xef  ffs ffc cmpv cmpzv extv extzv            arg 2
	 *   0xf0       insv                                      arg 3
	 */
	for(i=0xe0;i<=0xe7;i++) Optab[i].argt[1] |= ACCV;
	for(i=0xea;i<=0xef;i++) Optab[i].argt[2] |= ACCV;
	Optab[0xf0].argt[3] |= ACCV;
}

#endif /* VAXISA_H */
