/* Copyright (c) 1980 Regents of the University of California */
static char sccsid[] = "@(#)ascode.c 4.7 11/5/80";
#include <stdio.h>
#include "as.h"
#include "assyms.h"

/*
 * ascode.c -- instruction encoding: operands to VAX machine bytes.
 *
 * insout validates each operand against the access class and data type the
 * instruction table declares for it (read/write/modify/branch/address), then
 * putins emits the opcode and one operand specifier per argument, choosing the
 * addressing mode and the shortest displacement that fits.  The tables at the
 * top map operand sizes to loader reference types and lengths.  A jxxx pseudo
 * branch is diverted to ijxout (asjxxx.c) instead of being encoded here.
 */

/*
 * --std=3bsd forward-ref float-immediate reproduction.
 * 3BSD kept an operand's float value in a SEPARATE `doubval` field that a
 * later symbol-ref store did NOT overwrite, so a forward-referenced float
 * immediate (`movd $huge` before huge:) reused whatever float last occupied
 * that explist[] slot -- and slitflt/extlitflt emitted a 1-byte short literal
 * of THOSE stale bits (a bug; verified: the byte == extlitflt of the previous
 * float immediate in the same slot).  Our LP64 union overlays the value onto
 * e_xvalue, so the symbol's address clobbers it.  Shadow the per-slot float
 * here so we can reproduce 3BSD's stale value exactly.
 *
 * --std=32V CAVEAT: UNIX/32V `as` is a DIFFERENT assembler (Bell Labs, yacc-
 * based), not a descendant of this one.  It has the same class of bug (a
 * forward-ref float immediate is short-literalled from a stale slot value),
 * and this shadow correctly reproduces the SIZE/behavior for --std=32V -- but
 * the exact garbage byte does NOT match genuine 32V, because 32V's yacc parser
 * allocates and reuses its expression slots differently than the Berkeley
 * explist[] modelled here (measured: 32V emits 0x24 where this emits 3BSD's
 * 0x08 for libnm/exp.s).  That single byte, in that one construct, is 32V's own
 * internal artifact and is left unmatched by design; everything else in the 32V
 * corpus is byte-exact.  See setstdformat() in asmain.c for the other 32V gates.
 */
static uint32_t slotflt_msw[NEXP], slotflt_lsw[NEXP];
static char slotflt_valid[NEXP];

static void
record_slotflt(struct exp *xp) /* a real float literal now occupies xp's slot */
{
	int slot = xp - explist;

	if (slot >= 0 && slot < NEXP) {
		slotflt_msw[slot] = ((union Double *)xp)->vaxflt.vf_dmsw;
		slotflt_lsw[slot] = ((union Double *)xp)->vaxflt.vf_dlsw;
		slotflt_valid[slot] = 1;
	}
}

static int
slotflt_isshort(struct exp *xp) /* does the slot's stale float short-literal? */
{
	int slot = xp - explist;

	return slot >= 0 && slot < NEXP && slotflt_valid[slot] && slotflt_lsw[slot] == 0 && (slotflt_msw[slot] & LITFLTMASK) == slotflt_msw[slot];
}

static int
slotflt_byte(struct exp *xp) /* the short-literal byte for the slot's stale float */
{
	int slot = xp - explist;

	return (slot >= 0 && slot < NEXP) ? (int)(slotflt_msw[slot] >> 4) : 0;
}

/*
 *	Loader reference types  (plust PCREL) to bytes and lg bytes
 */
/* Hand-laid table: the column layout is the documentation. */
/* clang-format off */
/*		LEN1	LEN1+PC	LEN2	LEN2+PC	LEN4	LEN4+PC	LEN8	LEN8+PC*/
int	reflen[] = 	/* {LEN*+PCREL} ==> number of bytes */
{0,	0,	1,	1,	2,	2,	4,	4,	8,	8};	
int	lgreflen[] =	/* {LEN*+PCREL} ==> lg number of bytes */ 
{-1,	-1,	0,	0,	1,	1,	2,	2,	3,	3};

/*
 *	Sizes to Loader reference types and type flags
 */
/*0	1	2	3	4	5	6	7	8*/
int	len124[] = 	/* {1,2,4,8} ==> {LEN1, LEN2, LEN4, LEN8} */
{0,	LEN1,	LEN2,	0,	LEN4,	0,	0,	0,	LEN8};
char	mod124[] = 	/* {1,2,4,8} ==> {bits to construct operands */
{0,	0x00,	0x20,	0,	0x40,	0,	0,	0,	0};
int	type_124[] =	/* {1,2,4,8} ==> {TYPB, TYPW, TYPL, TYPQ} */
{0,	 TYPB,	TYPW,	 0,	 TYPL,	 0,	 0,	 0,	 TYPQ};

/*
 *	type flags to Loader reference and byte lengths
 */
/*TYPB	TYPW	TYPL	TYPQ	TYPF	TYPD	TYPG	TYPH */
int	ty_NORELOC[] =	/* {TYPB..TYPH} ==> {1 if relocation not OK */
{0,	0,	0,	1,	1,	1,	1,	1};
int	ty_LEN[] =	/* {TYPB..TYPH} ==> {LEN1..LEN8} (H=16 has no LEN code) */
{LEN1,	LEN2,	LEN4,	LEN8,	LEN4,	LEN8,	LEN8,	LEN8};
int	ty_nbyte[] =	/* {TYPB..TYPH} ==> {1,2,4,8,4,8,8,16} */
{1,	2,	4,	8,	4,	8,	8,	16};
int	ty_nlg[] =	/* {TYPB..TYPH} ==> lg{1,2,4,8,4,8,8,16} */
{0,	1,	2,	3,	2,	3,	3,	4};
/* clang-format on */

void
insout(int op, struct arg *ap, int nact)
{
	int jxxflg;
	register struct instab *ip;   /* the instruction */
	register struct arg *ap_walk; /* actual param walk */
	register int i;
	register int ap_type;	   /* actual param type */
	register int ap_type_mask; /* masked actual param */
	op &= 0x3FF;		   /* keep 0x100 (0xFD/G-H) and 0x200 (0xFF/bug*) escape bits */
	jxxflg = nact;
	if (nact < 0)
		nact = -nact;
	if (passno == 1) {
		ip = itab[op];
		if (nact < ip->i_nargs)
			yyerror("Too few arguments");
		if (nact > ip->i_nargs) {
			yyerror("Too many arguments");
			nact = ip->i_nargs;
		}
		/*
		 *	Check argument compatability with instruction template
		 */
		for (ap_walk = ap, i = 1; i <= nact; ap_walk++, i++) {
			ap_type = ap_walk->a_atype;
			ap_type_mask = ap_type & AMASK;
			/*
			 *	The switch value is >> by 3 so that the switch
			 *	code is dense, not implemented as a sequence
			 *	of branches but implemented as a casel.
			 *	In addition, cases ACCI and ACCR are added to force
			 *	dense switch code.
			 */
			switch (((fetcharg(ip, i - 1)) & ACCESSMASK) >> 3) { /* type of fp */
			case ACCI >> 3:
			case ACCR >> 3:
				break;
			case ACCB >> 3:
				if (!((ap_type_mask == AEXP) || (ap_type_mask == AIMM))) {
					yyerror("arg %d, branch displacement must be an expression", i);
					return;
				}
				break;
			case ACCA >> 3:
				switch (ap_type_mask) {
				case AREG:
					yyerror("arg %d, addressing a register", i);
					return;
				case AIMM:
					if (!(ap_type & ASTAR)) {
						yyerror("arg %d, addressing an immediate operand", i);
						return;
					}
				}
				break;
			case ACCM >> 3:
			case ACCW >> 3:
				switch (ap_type_mask) {
				case AIMM:
					if (!(ap_type & ASTAR)) {
						yyerror("arg %d, modifying a constant", i);
						return;
					}
				}
				break;
			} /* end of the switch on fp_type */
			if (ap_type & AINDX) {
				if (ap_walk->a_areg2 == 0xF) {
					yyerror("arg %d, PC used as index", i);
					return;
				}
				switch (ap_type_mask) {
				case AREG:
					yyerror("arg %d, indexing the register file", i);
					return;
				case AIMM:
					yyerror("arg %d, indexing a constant", i);
					return;
				case ADECR:
				case AINCR:
					if (ap_walk->a_areg1 == ap_walk->a_areg2) {
						yyerror("arg %d, indexing with modified register", i);
						return;
					}
					break;
				} /* end of switch on ap_type_mask */
			} /* end of AINDX */
		}
	} /* both passes here */
	if (jxxflg < 0)
		ijxout(op, ap, nact);
	else
		putins(op, ap, nact);
}

extern int d124;

void
putins(int op, register struct arg *ap, int n) /* n had better be positive */
{
	register struct exp *xp;
	register int argtype;
	int i;
	int reloc_how;

#ifdef DEBUG
	fflush(stdout);
#endif
	if (passno == 2) {
		if (outcounters) /* -C/--stats: tally this mnemonic */
			instrcounts[op & 0x3ff]++;
		goto PASS2;
	}

	dotp->e_xvalue += n + 1; /* 1 for the opcode, at least 1 per arg */
	if (op & 0x300)		 /* 2-byte escape (0xFD G/H, or 0xFF bug*): extra prefix byte */
		dotp->e_xvalue++;
	for (i = 0; i < n; i++, ap++) { /* some args take more than 1 byte */
		argtype = ap->a_atype;
		if (argtype & AINDX)
			dotp->e_xvalue++;
		/*
		 *	This switch has been fixed by enumerating the no action
		 *	alternatives (those that have 1 one byte of code)
		 *	so that a casel instruction is emitted.
		 */
		switch (argtype & ~(AINDX | ASTAR)) {
		case AREG:
		case ABASE:
		case ADECR:
		case AINCR:
			break;
		case AEXP:
			argtype = fetcharg(itab[op], i);
			if (argtype == ACCB + TYPB)
				break;
			if (argtype == ACCB + TYPW) {
				dotp->e_xvalue++;
				break;
			}
			/*
			 *	Reduces to PC relative
			 */
			dotp->e_xvalue += ap->a_dispsize;
			break;

		case ADISP:
			xp = ap->a_xp;
			if ((xp->e_xtype & XTYPE) != XABS || xp->e_xtype & XFORW) {
				dotp->e_xvalue += ap->a_dispsize;
				break;
			}
			if (xp->e_xvalue == 0 && !(argtype & ASTAR))
				break;
			dotp->e_xvalue++;
			if ((xp->e_xvalue < MINBYTE) || (xp->e_xvalue > MAXBYTE))
				dotp->e_xvalue++;
			if ((xp->e_xvalue < MINWORD) || (xp->e_xvalue > MAXWORD))
				dotp->e_xvalue += 2;
			break;

		case AIMM:
			if (ap->a_atype & ASTAR)
				argtype = TYPL;
			else {
				argtype = fetcharg(itab[op], i);
				if (argtype & ACCA)
					argtype = TYPL;
				else
					argtype &= TYPMASK;
				xp = ap->a_xp;
				if (((xp->e_xtype & XTYPE) == XABS) && (!(xp->e_xtype & XFORW)) && (xp->e_xvalue >= 0) && (xp->e_xvalue <= 63) && (xp->e_yvalue == 0)
				    /*
				     * 4.0+ excluded float/double from the raw
				     * 0..63 short-literal path (they use the
				     * floating slitflt form instead); pre-4.0
				     * (--std=3bsd) emits the value directly.
				     */
				    && (feat_float_shortlit_all || (argtype != TYPD)) && (feat_float_shortlit_all || (argtype != TYPF)) && (feat_float_shortlit_all || (argtype != TYPG)) && (feat_float_shortlit_all || (argtype != TYPH)))
					break;
			}
			switch (argtype) {
			case TYPD:
			case TYPF: {
				/*
				 * A float/double immediate is short if it is a
				 * short-literal float value.  pre-4.0 (--std=3bsd)
				 * also short-literalled a forward-referenced float
				 * immediate, reusing the stale float that last
				 * occupied this explist[] slot (see record_slotflt);
				 * 4.0+ (default) requires a genuine XABS&&!XFORW
				 * short-lit literal.
				 */
				int isshort;
				if (((xp->e_xtype & XTYPE) == XABS) && (!(xp->e_xtype & XFORW)) && slitflt(xp)) {
					isshort = 1;
					record_slotflt(xp);
				}
				else if (feat_fwdref_float_slot && ((xp->e_xtype & XFORW) || (xp->e_xtype & XTYPE) != XABS)) {
					/* forward-ref/symbol immediate only */
					isshort = slotflt_isshort(xp);
				}
				else
					isshort = 0;
				if (!isshort) /* it is NOT short */
					dotp->e_xvalue += ((argtype == TYPF) ? 4 : 8);
			} break;
			case TYPG:
			case TYPH:
				/*
				 * G/H_floating: only the (type-independent) 6-bit
				 * short literal is supported.  It adds no immediate
				 * data bytes -- the specifier byte is already counted
				 * above.  A non-short G/H immediate would need a
				 * G/H-format conversion the lexer does not do, so it
				 * is rejected rather than mis-emitted.
				 */
				if (!(((xp->e_xtype & XTYPE) == XABS) && (!(xp->e_xtype & XFORW)) && slitflt(xp)))
					yyerror("G/H_floating immediate must be a short-literal value");
				break;
			case TYPQ:
				dotp->e_xvalue += 8;
				break;
			case TYPL:
				dotp->e_xvalue += 4;
				break;
			case TYPW:
				dotp->e_xvalue += 2;
				break;
			case TYPB:
				dotp->e_xvalue += 1;
				break;
			} /*end of the switch on argtype*/
		} /*end of the switch on the type*/
	} /*end of looping for all arguments*/
	return;

PASS2:

#ifdef UNIX
	if (op & 0x200)	    /* 0xFF (ESCF) escape prefix for bugw/bugl */
		outb(0xff); /* (0x100 and 0x200 are mutually exclusive, so */
	if (op & 0x100)	    /* 0xFD (ESCD) escape prefix for G/H_floating */
		outb(0xfd); /*  at most one prefix byte is emitted here)   */
	outb(op & 0xff);    /* the opcode */
#endif			    /* UNIX */
#ifdef VMS
	*vms_obj_ptr++ = -1;
	*vms_obj_ptr++ = (char)op;
	dotp->e_xvalue += 1;
#endif /* VMS */

	for (i = 0; i < n; i++, ap++) { /* now for the arguments */
		argtype = ap->a_atype;
		xp = ap->a_xp;
		reloc_how = TYPNONE;
		if (argtype & AINDX) {
#ifdef UNIX
			{
				outb(0x40 | ap->a_areg2);
			}
#endif /* UNIX */
#ifdef VMS
			{
				*vms_obj_ptr++ = -1;
				*vms_obj_ptr++ = (0x40 | ap->a_areg2);
				dotp->e_xvalue += 1;
			}
#endif /* VMS */
			argtype &= ~AINDX;
		}
		if (argtype & ASTAR) {
			ap->a_areg1 |= 0x10;
			argtype &= ~ASTAR;
		}
		switch (argtype) {
		case AREG: /* %r */
			ap->a_areg1 |= 0x50;
			break;
		case ABASE: /* (%r) */
			ap->a_areg1 |= 0x60;
			break;
		case ADECR: /* -(%r) */
			ap->a_areg1 |= 0x70;
			break;
		case AINCR: /* (%r)+ */
			ap->a_areg1 |= 0x80;
			break;
		case AEXP: /* expr */
			argtype = fetcharg(itab[op], i);
			if (argtype == ACCB + TYPB) {
				ap->a_areg1 = argtype =
					xp->e_xvalue - (dotp->e_xvalue + 1);
				if (argtype < MINBYTE || argtype > MAXBYTE)
					yyerror("Branch too far");
				break;
			}
			if (argtype == ACCB + TYPW) {
				ap->a_areg1 = argtype = xp->e_xvalue -= dotp->e_xvalue + 2;
				xp->e_xtype = XABS;
				if (argtype < MINWORD || argtype > MAXWORD)
					yyerror("Branch too far");
				xp->e_xvalue = argtype >> 8;
				reloc_how = TYPB;
				break;
			}
			/* reduces to expr(pc) mode */
			ap->a_areg1 |= (0xAF + mod124[ap->a_dispsize]);
			reloc_how = type_124[ap->a_dispsize] + RELOC_PCREL;
			break;

		case ADISP: /* expr(%r) */
			ap->a_areg1 |= 0xA0;
			if ((xp->e_xtype & XTYPE) != XABS || xp->e_xtype & XFORW) {
				ap->a_areg1 += mod124[ap->a_dispsize];
				reloc_how = type_124[ap->a_dispsize];
				break;
			}
			if (xp->e_xvalue == 0 && !(ap->a_areg1 & 0x10)) {
				ap->a_areg1 ^= 0xC0;
				break;
			}
			reloc_how = TYPB;
			if ((xp->e_xvalue < MINBYTE) || (xp->e_xvalue > MAXBYTE)) {
				ap->a_areg1 += 0x20;
				reloc_how = TYPW;
			}
			if ((xp->e_xvalue < MINWORD) || (xp->e_xvalue > MAXWORD)) {
				ap->a_areg1 += 0x20;
				reloc_how = TYPL;
			}
			break;

		case AIMM: /* $expr */
			if (ap->a_atype & ASTAR)
				argtype = TYPL;
			else {
				argtype = fetcharg(itab[op], i);
				if (argtype & ACCA)
					argtype = TYPL;
				else
					argtype &= TYPMASK;
				if (((xp->e_xtype & XTYPE) == XABS) && !(xp->e_xtype & XFORW) && (xp->e_xvalue >= 0) && (xp->e_xvalue <= 63) && (xp->e_yvalue == 0)
				    /* see pass-1 note: pre-4.0 short-literals floats too */
				    && (feat_float_shortlit_all || (argtype != TYPF)) && (feat_float_shortlit_all || (argtype != TYPD)) && (feat_float_shortlit_all || (argtype != TYPG)) && (feat_float_shortlit_all || (argtype != TYPH))) {
					ap->a_areg1 = xp->e_xvalue;
					break;
				}
			}
			ap->a_areg1 |= 0x8F;
			reloc_how = argtype;
			if (reloc_how == TYPD || reloc_how == TYPF || reloc_how == TYPG || reloc_how == TYPH) {
				if (((xp->e_xtype & XTYPE) == XABS) && (!(xp->e_xtype & XFORW)) && (slitflt(xp))) {
					/* genuine short-literal float literal (the
					 * 6-bit encoding is type-independent, so the
					 * same byte serves F/D/G/H) */
					record_slotflt(xp);
					reloc_how = TYPNONE;
					ap->a_areg1 = extlitflt(xp);
				}
				else if (reloc_how == TYPG || reloc_how == TYPH) {
					/* G/H immediates need a G/H-format conversion the
					 * lexer does not perform; only the short-literal
					 * form is supported (see pass 1).  reloc_how set to
					 * TYPNONE so no garbage immediate is emitted. */
					yyerror("G/H_floating immediate must be a short-literal value");
					reloc_how = TYPNONE;
				}
				else if (feat_fwdref_float_slot && ((xp->e_xtype & XFORW) || (xp->e_xtype & XTYPE) != XABS) && slotflt_isshort(xp)) {
					/* pre-4.0 forward-ref bug: emit the short
					 * literal of the stale float left in this
					 * explist slot by the previous float
					 * immediate (see the ascode.c-top note).
					 * Only for forward-ref/symbol immediates;
					 * a plain non-short XABS float literal
					 * still takes the 0xffffffff path below.
					 * (--std=32V: exact byte differs from genuine
					 * 32V here -- see the top-of-file caveat.) */
					reloc_how = TYPNONE;
					ap->a_areg1 = slotflt_byte(xp);
				}
				else if (feat_float_imm_garbage && ((xp->e_xtype & XTYPE) == XABS) && (!(xp->e_xtype & XFORW))) {
					/*
					 * 3BSD as BUG (reproduced bit-for-bit,
					 * verified against genuine libnm.a + apsim):
					 * a float/double immediate that is NOT a
					 * short literal is emitted as garbage
					 * 0xffffffff (D low longword left 0), not
					 * the converted value.  Short-literal
					 * immediates and .float/.double DATA are
					 * unaffected.  Gated feat_float_imm_garbage,
					 * a 3BSD-only bug: UNIX/32V (a different
					 * assembler) converts it correctly and leaves
					 * the gate off, so 32V falls through to the
					 * real immediate.
					 */
					((union Double *)xp)->vaxflt.vf_single = 0xffffffff;
					((union Double *)xp)->vaxflt.vf_dmsw = 0xffffffff;
					((union Double *)xp)->vaxflt.vf_dlsw = 0x00000000;
				}
			}
			break;

		} /*end of the switch on argtype*/
		/*
		 *	use the first byte to describe the argument
		 */
#ifdef UNIX
		outb(ap->a_areg1);
#endif /* UNIX */
#ifdef VMS
		*vms_obj_ptr++ = -1;
		*vms_obj_ptr++ = (char)(ap->a_areg1);
		dotp->e_xvalue += 1;
		if ((vms_obj_ptr - sobuf) > 400) {
			write(objfil, sobuf, vms_obj_ptr - sobuf);
			vms_obj_ptr = sobuf + 1;
		}
#endif /* VMS */
		if (reloc_how != TYPNONE)
			outrel(xp, reloc_how);
	} /*end of the for to pick up all arguments*/
}
