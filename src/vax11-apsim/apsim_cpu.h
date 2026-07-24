/*
 * apsim_cpu.h -- part of apsim.c: one translation unit, #included in order
 * (see apsim.c); NOT a standalone header.
 *
 * The register file (R[0..15] + condition codes), trap/fault raising, and
 * the operand decoder -- driven by this toolchain's own vaxisa.h operand
 * signature tables (the same source das uses), not hand-transcribed.
 */
/* ---- CPU state --------------------------------------------------------- *
 * Per-LWP execution context is thread-local: one host thread runs each guest
 * LWP (see the GIL section below), so R[]/CC and the signal-delivery state
 * live in __thread storage instead of being swapped through a save area. */
static __thread uint32_t R[16]; /* r0..r11, ap=12, fp=13, sp=14, pc=15 */
#define AP 12
#define FP 13
#define SP 14
#define PC 15
static __thread int CC_N, CC_Z, CC_V, CC_C; /* condition codes */

static int Trace, TraceSys, Dbg;
/* APSIM_TRACEDIR: redirect the -s/-t trace to <dir>/trace.<pid> so a forked
 * guest tree yields one file per process instead of interleaving on stderr. */
static void
trace_reopen(void)
{
	char *d = getenv("APSIM_TRACEDIR"), path[512];
	if (!d || !(Trace || TraceSys))
		return;
	snprintf(path, sizeof path, "%s/trace.%d", d, (int)getpid());
	freopen(path, "w", stderr);
	setvbuf(stderr, 0, _IOLBF, 0);
}
static const char *Progname;

/* operand-signature model (constants, Optab, initoptab w/ the mnegw fix,
 * tybytes) is the shared generic VAX-11 layer -- see vaxisa/vaxisa.h. */
#include "vaxisa.h"
#include "vaxfp.h" /* bit-exact VAX F/D softfloat (the arithmetic core below) */

/* ---- traps ------------------------------------------------------------- */
/* recent-PC ring for post-mortem diagnostics, dumped by die() */
#define PCRING_N 16
static uint32_t g_pcring[PCRING_N];
static int g_pcri; /* next slot to write */
static int g_pcn;  /* entries recorded so far (saturates at PCRING_N) */
static void
pcring_dump(void)
{
	int k, cnt = g_pcn, first = (g_pcn < PCRING_N) ? 0 : g_pcri;
	if (cnt == 0)
		return; /* nothing executed yet */
	fprintf(stderr, "apsim: recent PCs (oldest..newest):");
	for (k = 0; k < cnt; k++)
		fprintf(stderr, " %08x", g_pcring[(first + k) % PCRING_N]);
	fprintf(stderr, "\n");
}
static void die(const char *fmt, ...) __attribute__((noreturn));
#include <stdarg.h>
static void
die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "apsim: ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
	pcring_dump();
	exit(2);
}
static void
fault(uint32_t va, const char *what)
{
	die("%s fault at 0x%08x (pc=0x%08x)", what, va, R[PC]);
}

/* ---- operand decode ---------------------------------------------------- *
 * Each operand is resolved to a descriptor: either a register (regnum>=0)
 * or a memory address.  For read/modify operands the value is loaded now;
 * for write/modify we keep where to store; for address/branch we keep the
 * effective address / target.  Auto-increment/decrement side effects are
 * applied as the specifier is decoded, exactly as the CPU does. */
struct opnd {
	int isreg; /* value/target is a register (regnum), else memory (addr) */
	int reg;
	uint32_t addr;
	uint32_t val;	     /* loaded value (read/modify), low 32 bits for Q/D */
	uint32_t val2;	     /* high 32 bits for TYPQ/TYPD */
	uint32_t val3, val4; /* upper 64 bits for TYPH / octaword (16 bytes) */
	int lit;	     /* operand was a short-literal/immediate */
};

static uint32_t
loadn(uint32_t a, int nb)
{
	return nb == 1 ? (uint32_t)rb(a) : nb == 2 ? (uint32_t)r16(a)
						   : r32(a);
}
static void
storen(uint32_t a, int nb, uint32_t v)
{
	if (nb == 1)
		wb(a, v);
	else if (nb == 2)
		w16(a, v);
	else
		w32(a, v);
}

/* decode one operand specifier at *pc, advancing *pc; access=ACCx, type=TYPx */
static void
decode_opnd(uint32_t *pc, int access, int type, struct opnd *o)
{
	int nb = tybytes(type);
	int spec, mode, reg;
	o->isreg = 0;
	o->reg = -1;
	o->addr = 0;
	o->val = 0;
	o->val2 = 0;
	o->val3 = 0;
	o->val4 = 0;
	o->lit = 0;

	if (access == ACCB) { /* branch displacement, no specifier byte */
		int32_t d;
		if (nb == 1)
			d = (int8_t)rb(*pc), *pc += 1;
		else
			d = (int16_t)r16(*pc), *pc += 2;
		o->addr = *pc + d; /* target (pc already past displacement) */
		return;
	}
	spec = rb((*pc)++);
	mode = (spec >> 4) & 0xf;
	reg = spec & 0xf;

	if (mode < 4) { /* short literal 0..63 */
		o->lit = 1;
		o->val = spec;
		o->val2 = 0;
		if (type == TYPF || type == TYPD) {
			/* 6-bit float short literal -> F/D bit pattern */
			int frac = spec & 7, exp = (spec >> 3) & 7;
			uint32_t f = ((uint32_t)(exp + 128) << 7) | ((uint32_t)frac << 4);
			if (type == TYPF) {
				o->val = f;
			} else {
				o->val = (f << 16);
				o->val2 = 0;
			} /* D low word carries the F-ish bits swapped */
			/* NB: exact D short-literal layout handled where used */
			o->val = f;
			o->val2 = 0;
		}
		return;
	}
	if (mode == 4) { /* indexed: [Rx] then base specifier follows */
		int ireg = reg;
		struct opnd base;
		decode_opnd(pc, access, type, &base); /* base operand */
		/* index scales by operand size; only meaningful for memory bases */
		base.addr += R[ireg] * nb;
		*o = base;
		if (!o->isreg) {
			if (access == ACCR || access == ACCM) {
				o->val = loadn(o->addr, nb);
				if (nb >= 8)
					o->val2 = r32(o->addr + 4);
				if (nb >= 16) {
					o->val3 = r32(o->addr + 8);
					o->val4 = r32(o->addr + 12);
				}
			}
		}
		return;
	}
	switch (mode) {
	case 5: /* Rn */
		o->isreg = 1;
		o->reg = reg;
		if (access == ACCR || access == ACCM) {
			o->val = R[reg];
			if (nb >= 8)
				o->val2 = R[(reg + 1) & 15];
			if (nb >= 16) {
				o->val3 = R[(reg + 2) & 15];
				o->val4 = R[(reg + 3) & 15];
			}
		}
		return;
	case 6: /* (Rn) */
		o->addr = R[reg];
		break;
	case 7: /* -(Rn) */
		R[reg] -= nb;
		o->addr = R[reg];
		break;
	case 8:			 /* (Rn)+  or  immediate if reg==PC */
		if (reg == PC) { /* #immediate: nb bytes follow */
			o->lit = 1;
			o->addr = *pc;
			o->val = loadn(*pc, nb < 8 ? nb : 4);
			if (nb >= 8)
				o->val2 = r32(*pc + 4);
			if (nb >= 16) {
				o->val3 = r32(*pc + 8);
				o->val4 = r32(*pc + 12);
			}
			*pc += nb;
			return;
		}
		o->addr = R[reg];
		R[reg] += nb;
		break;
	case 9: /* *(Rn)+  or  *#absolute if reg==PC */
		if (reg == PC) {
			o->addr = r32(*pc);
			*pc += 4;
		} else {
			o->addr = r32(R[reg]);
			R[reg] += 4;
		}
		break;
	case 10:
	case 11: /* byte displacement (deferred if 11) */
	case 12:
	case 13: /* word displacement (deferred if 13) */
	case 14:
	case 15: { /* long displacement (deferred if 15) */
		int dn = (mode >> 1) == 5 ? 1 : (mode >> 1) == 6 ? 2
								 : 4;
		int32_t d;
		uint32_t ea;
		if (dn == 1)
			d = (int8_t)rb(*pc), *pc += 1;
		else if (dn == 2)
			d = (int16_t)r16(*pc), *pc += 2;
		else
			d = (int32_t)r32(*pc), *pc += 4;
		ea = (reg == PC ? *pc : R[reg]) + d;
		if (mode & 1)
			ea = r32(ea); /* deferred: one more indirection */
		o->addr = ea;
		break;
	}
	default:
		die("bad addressing mode %d (pc=0x%08x)", mode, R[PC]);
	}
	if (access == ACCR || access == ACCM) {
		o->val = loadn(o->addr, nb < 8 ? nb : 4);
		if (nb == 8)
			o->val2 = r32(o->addr + 4);
	}
}

/* store a result back to a write/modify operand */
static void
store_opnd(struct opnd *o, int type, uint32_t v)
{
	int nb = tybytes(type);
	if (o->isreg) {
		if (nb == 1)
			R[o->reg] = (R[o->reg] & ~0xffu) | (v & 0xff);
		else if (nb == 2)
			R[o->reg] = (R[o->reg] & ~0xffffu) | (v & 0xffff);
		else
			R[o->reg] = v;
	} else
		storen(o->addr, nb, v);
}
static void
store_opnd_q(struct opnd *o, uint32_t lo, uint32_t hi)
{
	if (o->isreg) {
		R[o->reg] = lo;
		R[(o->reg + 1) & 15] = hi;
	} else {
		w32(o->addr, lo);
		w32(o->addr + 4, hi);
	}
}
/* store an octaword / H_floating result (16 bytes = 4 longwords) */
static void
store_opnd_o(struct opnd *o, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3)
{
	if (o->isreg) {
		R[o->reg] = v0;
		R[(o->reg + 1) & 15] = v1;
		R[(o->reg + 2) & 15] = v2;
		R[(o->reg + 3) & 15] = v3;
	} else {
		w32(o->addr, v0);
		w32(o->addr + 4, v1);
		w32(o->addr + 8, v2);
		w32(o->addr + 12, v3);
	}
}

/* sign-extend a loaded operand value of the given type to 32 bits */
static int32_t
sext(uint32_t v, int type)
{
	if (type == TYPB)
		return (int8_t)v;
	if (type == TYPW)
		return (int16_t)v;
	return (int32_t)v;
}
