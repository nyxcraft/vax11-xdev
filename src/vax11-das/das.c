/*
 * das -- a disassembler for this toolchain's a.out, object (.o), and archive
 * (.a) files.  The inverse of this toolchain's `as'.
 *
 *  - A bare object (.o) disassembles to one listing.
 *  - A linked a.out is split back into per-object listings using the N_FN
 *    file-name symbols `ld' leaves in the symbol table (each marks where an
 *    input object's text begins).
 *  - An archive (.a) disassembles each member to its own listing.
 *
 * Available debugging symbols label functions (text), variables (data/bss),
 * and branch/call targets.  A single listing (a bare .o, or an a.out with no
 * N_FN boundaries) goes to stdout.  When there are several listings to
 * separate -- an a.out split by N_FN, or archive members -- each is written
 * to its own <stem>.<object>.dis file; -p forces all of them to stdout.
 *
 * Runs on the LP64 host; reads the on-disk VAX a.out formats explicitly
 * (int32_t/uint32_t, never struct overlay of the host's own `long'), so it
 * is endian/word-size clean, modeled on pdp11-bsd29-toolchain/das.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "a.out.h"
#include "ar.h"

/* ---- the file being disassembled ---------------------------------------- */
static unsigned char *F;
static long FLEN;

static uint32_t w32(long off){
	if(off<0 || off+3>=FLEN) return 0;
	return (uint32_t)F[off] | ((uint32_t)F[off+1]<<8) |
	       ((uint32_t)F[off+2]<<16) | ((uint32_t)F[off+3]<<24);
}
static int w16(long off){
	if(off<0 || off+1>=FLEN) return 0;
	return F[off] | (F[off+1]<<8);
}
static int w8(long off){
	if(off<0 || off>=FLEN) return 0;
	return F[off];
}

/* Longest symbol name das will carry.  Names come from an untrusted string
 * table, so the copy is capped -- this keeps the fixed operand and instruction
 * buffers below from being overrun by a malformed object's over-long name. */
#define DAS_MAXSYM 48

/* malloc that never returns NULL: a malformed object can name a huge symbol or
 * relocation count, and an unchecked malloc failure would be a NULL write. */
static void *xmalloc(size_t n){
	void *p = malloc(n ? n : 1);
	if(!p){ fprintf(stderr, "das: out of memory\n"); exit(1); }
	return p;
}

#define QMAGIC 0314	/* NetBSD/OpenBSD "compact" demand-load magic */
#define MIDTAG_TXTADDR 0x1000	/* VAX a.out page: MID-tagged text loads here */

/* NetBSD/OpenBSD a.out stamp the machine id into the first longword:
 * htobe32(flags<<26 | mid<<16 | magic).  Read little-endian (w32) that word has
 * its high 16 bits SET, where a classic magic leaves them zero; decode the
 * big-endian value and accept only a real magic with a nonzero mid.  Returns 1
 * and stores the decoded magic when the word at `base' is MID-tagged. */
static int midmag(long base, uint32_t *magp){
	uint32_t le=w32(base), be, mg, md;
	if(!(le & 0xffff0000u)) return 0;
	be = (uint32_t)(F[base]&0xff)<<24 | (uint32_t)(F[base+1]&0xff)<<16
	   | (uint32_t)(F[base+2]&0xff)<<8 | (uint32_t)(F[base+3]&0xff);
	mg = be & 0xffffu; md = (be>>16) & 0x3ffu;
	if(!md || (mg!=OMAGIC && mg!=NMAGIC && mg!=ZMAGIC && mg!=QMAGIC)) return 0;
	if(magp) *magp = mg;
	return 1;
}

/* ---- symbols -------------------------------------------------------------
 * VAX nlist names are string-table based (n_strx into a separate string
 * table), unlike PDP-11's inline 8-char names -- so each symbol carries a
 * malloc'd name here rather than a fixed array. */
struct sym { char *name; int type; uint32_t value; int dup; };
static struct sym *Sym;
static int NSym;

#define BASETYPE(t)	((t) & N_TYPE)
#define ISEXT(t)	((t) & N_EXT)

static int Asm;					/* -a: emit reassemblable source */
static long Tbase, Dbase, RTbase, RDbase;	/* text/data + their reloc areas */
static uint32_t Tsize, Dsize, Bsz; static int HasReloc;
/* das works in one address space with text at 0.  For a.out (and our own ELF)
 * data follows text immediately, so the data base is Tsize and bss's is
 * Tsize+Dsize; a THIRD-PARTY ELF can leave a vaddr gap between the segments, so
 * the base is set explicitly (data_vaddr-text_vaddr etc.) rather than assumed.
 * Defaulting them to the contiguous values keeps every a.out path identical. */
static uint32_t Daddr, Baddr;

/* ---- relocation ----------------------------------------------------------
 * Sparse: only relocated locations have an entry (unlike PDP-11's dense
 * per-word table), each carrying its own r_address (0-based within its
 * segment). Read explicitly to match struct relocation_info's on-disk
 * layout (see cross/a.out.h): int32_t r_address, then a 4-byte bitfield
 * word (symbolnum:24, pcrel:1, length:2, extern:1, pad:4). */
struct rel { uint32_t addr; uint32_t symnum; int pcrel, len, ext; };
static struct rel *Trel, *Drel; static int NTrel, NDrel;

static void readrel(long off, int n, struct rel **out, int *nout)
{
	struct rel *r = n>0 ? xmalloc(n*sizeof(struct rel)) : 0;
	int i;
	for(i=0;i<n;i++){
		long o=off+i*8;
		uint32_t addr=w32(o), word=w32(o+4);
		r[i].addr=addr;
		r[i].symnum=word & 0xffffff;
		r[i].pcrel=(word>>24)&1;
		r[i].len=(word>>25)&3;
		r[i].ext=(word>>27)&1;
	}
	*out=r; *nout=n;
}

/* the relocation entry for the operand/data word at file offset `wo', or 0 */
static struct rel *relat(long wo)
{
	int i;
	if(!HasReloc) return 0;
	if(wo>=Tbase && wo<Tbase+Tsize){
		uint32_t a=wo-Tbase;
		for(i=0;i<NTrel;i++) if(Trel[i].addr==a) return &Trel[i];
	} else if(wo>=Dbase && wo<Dbase+Dsize){
		uint32_t a=wo-Dbase;
		for(i=0;i<NDrel;i++) if(Drel[i].addr==a) return &Drel[i];
	}
	return 0;
}

/* if the word/long at `wo' relocates against an EXTERNAL symbol, format it
 * with `fmt' (one %s) into `out' and return 1; else 0. addend is the raw
 * value already read from the file. */
static int OpExtReloc;	/* set by relexp() on success: this operand's numeric
			 * address is an unresolved external reference, not a
			 * real address -- its raw bytes (typically a zero
			 * placeholder) must never be treated as a followable
			 * code address by the caller. */
static int relexp(long wo, int32_t addend, char *fmt, char *out)
{
	struct rel *r=relat(wo);
	if(r && r->ext && r->symnum<(unsigned)NSym){
		char s[256];
		if(addend) sprintf(s,"%s+%d",Sym[r->symnum].name,addend);
		else strcpy(s,Sym[r->symnum].name);
		sprintf(out,fmt,s);
		OpExtReloc=1;
		return 1;
	}
	return 0;
}

/* ---- synthetic local labels ------------------------------------------------
 * Numbered local labels (`1:'/`1f'/`1b') aren't written to the symbol table
 * by this assembler (they resolve in-memory during assembly) -- so a branch
 * target with no named symbol gets an objdump-style synthetic label
 * `.L<addr>', emitted at its definition and used by every reference. */
static int segof(uint32_t a){
	if(a<Tsize) return N_TEXT;
	if(a>=Daddr && a<Daddr+Dsize) return N_DATA;
	if(a>=Baddr && a<Baddr+Bsz) return N_BSS;
	return -1;
}
static uint32_t *AuxSet; static char *AuxDone; static int NAuxSet, NAuxCap;
/* AuxSet/AuxDone grow together (a huge stripped binary like f77pass1 needs
 * >4600 synthetic LL labels; a fixed 4096 cap silently dropped the excess,
 * leaving case-table "-LLtabstart" anchors undefined -> "Relocation error"). */
static void add_aux(uint32_t a){ int i; for(i=0;i<NAuxSet;i++) if(AuxSet[i]==a) return;
	if(NAuxSet>=NAuxCap){ int oc=NAuxCap; NAuxCap = NAuxCap? NAuxCap*2 : 4096;
		AuxSet=realloc(AuxSet,NAuxCap*sizeof(uint32_t));
		AuxDone=realloc(AuxDone,NAuxCap); memset(AuxDone+oc,0,NAuxCap-oc); }
	AuxSet[NAuxSet++]=a; }
static int in_aux(uint32_t a){ int i; for(i=0;i<NAuxSet;i++) if(AuxSet[i]==a) return 1; return 0; }
/* Synthetic label names are 'LL'-prefixed on purpose: as drops any symbol
 * with name[0]=='L' and tag LABELID from the output symbol table (symwrite/
 * freezesymtab, the same rule that hides the compiler's own L<n> locals) --
 * so a synthetic label defined as an ordinary label costs NOTHING in the
 * reassembled symtab, exactly like the original's numbered/L locals it
 * stands in for. Verified: no real symbol in either corpus starts with
 * "LL", and both a forward-referenced text LL label and a .long-referenced
 * data LL label assemble correctly and vanish from nm output. (Exception:
 * a synthetic that must be declared via .lcomm -- bss -- gets a non-LABELID
 * tag and IS written; unavoidable, see dump_bss.) */
/* -O: emit the listing the way GNU objdump does, so vax11-objdump can hand
 * disassembly straight through instead of carrying a second decoder.  Only the
 * PRESENTATION changes -- addresses colon-tabbed, hex bytes space-separated,
 * labels as "<addr> <name>:" -- because the moment the two differ in what they
 * DECODE rather than how they print it, one of them is wrong and nobody finds
 * out. */
int Objd;

static void emitaddr(FILE *out, uint32_t addr)
{
	/* Just the address and colon.  What separates it from the hex differs
	 * by line KIND, not by mode -- instructions used one space and the
	 * data directives two -- so the caller supplies it and the default
	 * listing stays byte-identical to what it always was. */
	if(Objd) fprintf(out, "%8x:", addr);
	else     fprintf(out, "\t%08x:", addr);
}

static void emithex(FILE *out, unsigned v)
{
	fprintf(out, Objd ? "%02x " : "%02x", v);
}

static void emitgap(FILE *out, int n)
{
	int i;

	for(i=n;i<8;i++) fprintf(out, Objd ? "   " : "  ");
	fprintf(out, Objd ? "\t" : "  ");
}

static char *synthname(uint32_t a){ static char b[24]; sprintf(b,"LL%u",a); return b; }

/* Best label for an address in a given segment. Prefers exact match,
 * external over local. */
static int is_ident(const char *s);
static char *labelat(uint32_t addr, int seg)
{
	int i, best=-1;
	for(i=0;i<NSym;i++){
		if(BASETYPE(Sym[i].type)!=seg) continue;
		if(Sym[i].value!=addr) continue;
		if(!Sym[i].name[0]) continue;			/* empty name: unusable as a label */
		if(Asm && !is_ident(Sym[i].name)) continue;	/* as can't tokenize it */
		/* A name defined at more than one address (a linked executable's
		 * per-object filename locals like "mknod.o", or repeated statics)
		 * is unusable as a label: das emits it once (dedup), so a branch or
		 * operand resolved to a DIFFERENT instance would bind to the wrong
		 * address on reassembly (etc/mknod: "bcs mknod.o" -> the 0x4c copy,
		 * ~5KB from the 0x140 target -> "Branch too far").  Skip it so
		 * orsynth places a unique synthetic LL label at the exact address.
		 * Objects have no duplicate names, so this never fires there. */
		if(Asm && Sym[i].dup) continue;
		if(best<0 || (ISEXT(Sym[i].type) && !ISEXT(Sym[best].type))) best=i;
	}
	return best<0 ? 0 : Sym[best].name;
}
/* nearest defined label at or below `val' in segment `seg' (for
 * symbol+offset references); *base = its value. */
static char *nearestlabel(uint32_t val, int seg, uint32_t *base)
{
	int i, best=-1;
	for(i=0;i<NSym;i++){
		if(BASETYPE(Sym[i].type)!=seg || !Sym[i].name[0]) continue;
		if(Sym[i].value>val) continue;
		/* A name defined at >1 address (or one as can't tokenize) is unusable
		 * as a symbol+offset anchor for the same reason as in labelat: das
		 * emits it once, so a reference to the wrong instance binds far away
		 * (pxp/pdx/dbx "beql _header+43" -> _header is at both a text and a
		 * bss address -> "Branch too far").  Skip it so orsynth falls to a
		 * unique synthetic LL label.  No-op for objects (no duplicate names). */
		if(Asm && Sym[i].dup) continue;
		if(best<0 || Sym[i].value>Sym[best].value
		   || (Sym[i].value==Sym[best].value && ISEXT(Sym[i].type))) best=i;
	}
	if(best<0) return 0;
	*base=Sym[best].value;
	return Sym[best].name;
}
/* a named symbol at exactly targ, else nearest+offset, else a synthetic
 * `.L<targ>' when targ falls in a known segment; else null. */
static char *orsynth(uint32_t targ)
{
	char *l; uint32_t base; static char b[96]; int seg;
	if((l=labelat(targ,N_TEXT))!=0) return l;
	if((l=labelat(targ,N_DATA))!=0) return l;
	if((l=labelat(targ,N_BSS))!=0) return l;
	seg=segof(targ);
	if(seg>=0 && (l=nearestlabel(targ,seg,&base))!=0 && base!=targ){
		sprintf(b,"%s+%u",l,targ-base); return b;
	}
	if(seg<0) return 0;
	add_aux(targ);
	return synthname(targ);
}

/* exact-match label at targ/seg restricted to one locality (ext or local) */
static char *labelat_loc(uint32_t addr, int seg, int wantext)
{
	int i;
	for(i=0;i<NSym;i++)
		if(BASETYPE(Sym[i].type)==seg && Sym[i].value==addr && Sym[i].name[0]
		   && !ISEXT(Sym[i].type)==!wantext)
			return Sym[i].name;
	return 0;
}
/* nearest-at-or-below label restricted to one locality */
static char *nearest_loc(uint32_t val, int seg, uint32_t *base, int wantext)
{
	int i, best=-1;
	for(i=0;i<NSym;i++){
		if(BASETYPE(Sym[i].type)!=seg || !Sym[i].name[0]) continue;
		if(!ISEXT(Sym[i].type) != !wantext) continue;
		if(Sym[i].value>val) continue;
		if(best<0 || Sym[i].value>Sym[best].value) best=i;
	}
	if(best<0) return 0;
	*base=Sym[best].value;
	return Sym[best].name;
}
/* Choose the anchor symbol for a value covered by a NON-EXTERN relocation.
 * The reloc's segment code records more than the segment: bit 0 (N_EXT) is
 * set iff the symbol the ORIGINAL source used to name this address was
 * declared .globl (verified empirically: ".long localsym" assembles to
 * symnum 6, ".long globalsym" to 7, byte-identical text either way).
 * orsynth() alone prefers external names, silently flipping 6 into 7
 * whenever the original used a (now-stripped) local label but a global
 * happens to exist at/below the address. Honor the recorded locality:
 * exact-match symbol of the right kind, else nearest-below of the right
 * kind + offset, else (for the local case) a synthetic LL label -- which
 * both names the address and, being invisible in the output symtab (see
 * synthname), reproduces exactly what the original's local label did. */
/* Can a label definition actually be placed at exactly `targ' in the -a
 * output? Almost always yes (bss via .lcomm; data and unreached text are
 * emitted byte-granularly, splitting around any label) -- with two
 * exceptions where no label line can exist: strictly inside a decoded
 * instruction (Mark==2), and strictly inside a relocation-carrying
 * word/long (which must be emitted as one .word/.long to keep its
 * relocation -- splitting it into .bytes would silently drop the reloc).
 * Synthesizing an anchor label at an infeasible address leaves the name
 * undefined, which `as` silently resolves as an undefined external with
 * value 0 -- a CONTENT bug (found via trap.o: a non-ext text reloc whose
 * stored address points mid-instruction into another routine). */
static unsigned char *Mark;	/* defined below with the control-flow walk */
static int label_feasible(uint32_t targ)
{
	int seg=segof(targ), i;
	long wo;
	if(seg==N_BSS) return 1;
	if(seg<0) return 0;
	if(seg==N_TEXT){
		if(Mark && targ<Tsize && Mark[targ]==2) return 0;
		wo = Tbase+targ;
	} else
		wo = Dbase+(targ-Daddr);
	for(i=1;i<=3;i++){
		struct rel *r = relat(wo-i);
		if(r){ int n = r->len==2?4 : r->len==1?2 : 1; if(n>i) return 0; }
	}
	return 1;
}

static char *relanchor(uint32_t targ, struct rel *r)
{
	static char b[256];
	char *l; uint32_t base; int segwant, wantext;
	if(!r || r->ext) return orsynth(targ);
	wantext = r->symnum & 1;
	segwant = r->symnum & ~1;
	if(segwant==N_ABS){
		/* anchored against an ABSOLUTE symbol (locore's external .set
		 * constants: "$_Syssize+n") -- match by value, not address */
		if((l=labelat_loc(targ,N_ABS,wantext))!=0) return l;
		if((l=nearest_loc(targ,N_ABS,&base,wantext))!=0){
			sprintf(b,"%s+%d",l,(int32_t)(targ-base)); return b;
		}
		return orsynth(targ);
	}
	if(segof(targ)!=segwant){
		/* stored value outside the anchor's segment: a biased address,
		 * classically the VAX system-space form "symbol+0x80000000"
		 * (locore's boot code: mtpr $_Sysmap+0x80000000,...). Anchor at
		 * the unbiased address and carry the bias as an addend -- any
		 * right-segment/right-locality anchor reproduces the exact
		 * bytes AND the exact reloc, since a non-ext reloc records no
		 * symbol identity. Without this the value fell through to a
		 * plain numeric immediate and the RELOC WAS SILENTLY DROPPED. */
		uint32_t alt = targ & 0x7fffffff;
		if(segof(alt)==segwant){
			if((l=labelat_loc(alt,segwant,wantext))!=0){
				sprintf(b,"%s+%d",l,(int32_t)(targ-alt)); return b;
			}
			if((l=nearest_loc(alt,segwant,&base,wantext))!=0){
				sprintf(b,"%s+%d",l,(int32_t)(targ-base)); return b;
			}
		}
		return orsynth(targ);
	}
	if((l=labelat_loc(targ,segwant,wantext))!=0) return l;
	if((l=nearest_loc(targ,segwant,&base,wantext))!=0 && base!=targ){
		sprintf(b,"%s+%u",l,targ-base); return b;
	}
	/* Listing mode does not have to reproduce the reloc's exact bytes, so a
	 * symbol of the OTHER locality at the address is a better anchor than a
	 * synthetic one -- this is what makes a section reloc against a defined
	 * GLOBAL (which is how `as -melf' spells `movl _dat') print `_dat', not
	 * `LL<addr>'.  Withheld under -a, where the locality must match to
	 * reproduce the non-ext reloc (see the biased-address note above). */
	if(!Asm){
		if((l=labelat(targ,segwant))!=0) return l;
		if((l=nearestlabel(targ,segwant,&base))!=0 && base!=targ){
			sprintf(b,"%s+%u",l,targ-base); return b;
		}
	}
	if(!wantext && label_feasible(targ)){ add_aux(targ); return synthname(targ); }
	return orsynth(targ);	/* right-locality anchor impossible: best effort
				 * (correct bytes; the reloc's ext bit may differ) */
}

/* ---- VAX D_FLOATING short literal -----------------------------------------
 * A 6-bit short-literal operand for a TYPF/TYPD operand encodes one of 64
 * "nice" floating values directly in the mode byte: value = 2^(hi3-1) *
 * (1 + lo3/8), where the 6 bits split as exponent-ish hi3 (bits 5-3) and
 * fraction lo3 (bits 2-0) -- reversed from this assembler's own encode-side
 * `slitflt'/`extlitflt' (LITFLTMASK 0x43F0 on the D_FLOATING MSW). */
/* value * 10000, exact in integer arithmetic (no host float): the short-float
 * value is (8+frac)*2^(exp-4), and *10000 == (8+frac)*625*2^exp. */
static long sfloat_x10000(int code)
{
	int exp = (code>>3)&7, frac=code&7;
	return (long)(8+frac) * 625 * (1L<<exp);
}

/* ---- register names -------------------------------------------------------
 * matches this assembler's own predefined names (aspseudo.c): r0..r11,
 * ap=12, fp=13, sp=14, pc=15. */
static char *regname(int r)
{
	static char b[4];
	switch(r){ case 12: return "ap"; case 13: return "fp";
		   case 14: return "sp"; case 15: return "pc"; }
	sprintf(b,"r%d",r); return b;
}

/* ---- opcode table ----------------------------------------------------------
 * Built directly from this toolchain's own as/instrs (the assembler's own
 * mnemonic/opcode/operand-signature table), so the decoder is guaranteed to
 * agree with what this project's `as' accepts. Several mnemonics share one
 * opcode byte (e.g. clrl/clrq, or movad/movaq) -- machine-indistinguishable;
 * one canonical name per byte is kept (whichever OP() line for that byte is
 * seen first below). */
/* operand-signature model (constants, Optab, initoptab, tybytes) is the shared
 * generic VAX-11 layer -- see vaxisa/vaxisa.h. */
#include "vaxisa.h"

/* ---- control flow --------------------------------------------------------- */
#define CF_NEXT 0	/* falls through */
#define CF_COND 1	/* conditional branch: fall-through AND target */
#define CF_JUMP 2	/* unconditional branch/jmp: target only */
#define CF_CALL 3	/* jsb/bsbb/bsbw/calls/callg: fall-through AND target */
#define CF_STOP 4	/* ret/rsb/rei/halt/computed jmp: no fall-through */
#define CF_CASE 5	/* case: table of word displacements follows */
static int CFtype; static uint32_t CFtarg; static int CFtaken;
static int CFcallmask;	/* CFtarg is a calls/callg target: 2-byte entry mask follows it */
static int CFntab;	/* case: number of table entries (limit+1), or -1 if unknown */

static int Iaddr;	/* address of the instruction currently being decoded */

/* ---- operand decode --------------------------------------------------------
 * Decode one operand specifier starting at file offset *po (address *paddr).
 * access/type describe what this instruction's table says the operand is.
 * Advances *po and *paddr past the specifier and any extension bytes.
 *
 * Sets OpAddrValid/OpAddrValue whenever the operand resolves to an address
 * (PC-relative or absolute) -- this happens for perfectly ordinary data
 * references too (e.g. "cvtlb $27,_u+197"'s destination), NOT just control
 * transfers, so it must NOT be treated as a branch/call target by itself.
 * decode() alone decides, by opcode, which specific operand (if any) is
 * actually a control-flow target and promotes it to CFtaken/CFtarg. */
static void fmtoperand(int access, int type, long *po, uint32_t *paddr, char *out);

/* set by fmtoperand whenever it decodes a literal/immediate value (short
 * literal or $imm); used by decode() to read case's table-size operand. */
static int OpLitValid; static int32_t OpLitValue;
static int OpImmediate;	/* operand used short-literal or $immediate mode --
			 * illegal for an address-class (ACCA) operand, as
			 * as itself enforces ("addressing an immediate
			 * operand"); seeing one is proof of a misaligned
			 * decode, same theorem as literal-as-write-dest */
static int OpRegMode;	/* operand used register mode Rn directly; illegal for
			 * an address-class (ACCA) operand ("addressing a
			 * register") -- another misaligned-decode proof */
static int OpIndexed;	/* operand used index mode [Rx]; indexing a short-
			 * literal/$immediate base is illegal ("indexing a
			 * constant") -- another misaligned-decode proof */
static int OpAddrValid; static uint32_t OpAddrValue;
/* set (never cleared here -- decode() owns the one-time per-instruction
 * reset) whenever an operand's encoding is one `as' cannot be told to
 * reproduce via ordinary symbolic syntax: a D/F_FLOATING short literal (its
 * matching encode-side optimization in ascode.c only ever fires for an
 * expression that already carries a resolved floating bit pattern, which a
 * plain "$1"-style literal never populates -- verified directly against
 * ascode.c/asscan.c, not a guess), or a register-relative displacement
 * whose original width is wider than as's codegen will ever choose on its
 * own for a resolved constant (also verified directly: ascode.c's ADISP
 * case unconditionally shrinks to the smallest byte/word/long size that
 * fits, with no override, for any already-known value). When this fires,
 * the caller (disasm_text) emits the instruction as raw .byte bytes
 * instead of the normal decoded mnemonic line -- .byte reproduces exact
 * bytes unconditionally, sidestepping the grammar limitation entirely
 * rather than accepting a wrong-but-assembles (or crashing) substitute. */
static int OpUnrepro;

/* smallest of byte/word/long (1/2/4) that fits d as a signed displacement --
 * matches MINBYTE/MAXBYTE/MINWORD/MAXWORD in as.h exactly, since this
 * mirrors as's own ADISP shrink-cascade. */
static int minwidth(int32_t d)
{
	if(d>=-128 && d<=127) return 1;
	if(d>=-32768 && d<=32767) return 2;
	return 4;
}

static void fmtindexed(int access, int type, long *po, uint32_t *paddr, char *out, int idxreg)
{
	char base[256];
	fmtoperand(access, type, po, paddr, base);
	sprintf(out, "%s[%s]", base, regname(idxreg));
}

static void fmtoperand(int access, int type, long *po, uint32_t *paddr, char *out)
{
	int spec = w8(*po); (*po)++; (*paddr)++;
	int mode, reg;

	OpLitValid=0; OpAddrValid=0; OpExtReloc=0; OpImmediate=0; OpIndexed=0; OpRegMode=0;
	if((spec & 0xc0) == 0 && spec < 0x40){	/* short literal: byte itself is the value (0-63) */
		OpLitValid=1; OpLitValue=spec; OpImmediate=1;
		if(type==TYPF || type==TYPD || type==TYPG || type==TYPH){
			/* the classic 0f/0d float-literal syntax, exactly what the
			 * original sources write (libnm sin.s: "$0d1.0e+0") -- our
			 * as mis-assembled these until its LP64 union-aliasing bug
			 * was fixed (slitflt/outrel, see as.h/assyms.c), which is
			 * why this case used to be byte-spliced as unreproducible.
			 * All 64 encodable values are N/16, so the .4f form is exact
			 * and computed in integer arithmetic (no host float).  The
			 * short-literal VALUE is type-independent, so G/H print with
			 * the same digits and their own 0g/0h tag (as accepts them). */
			{ long v=sfloat_x10000(spec);
			  int c = type==TYPF?'f' : type==TYPD?'d' : type==TYPG?'g' : 'h';
			  sprintf(out,"$0%c%ld.%04lde+0", c, v/10000, v%10000); }
		} else
			sprintf(out,"$%d", spec);
		return;
	}
	mode = (spec>>4)&0xf; reg = spec&0xf;
	if(mode==4){				/* indexed: base operand follows */
		fmtindexed(access, type, po, paddr, out, reg);
		OpIndexed=1;	/* set after the base decode (fmtoperand reset it) */
		return;
	}
	switch(mode){
	case 5: strcpy(out, regname(reg)); OpRegMode=1; break;
	case 6: sprintf(out, "(%s)", regname(reg)); break;
	case 7: sprintf(out, "-(%s)", regname(reg)); break;
	case 8:
		if(reg==15){			/* $literal */
			long wo=*po; int n=tybytes(type); int32_t v; char rel[256];
			OpImmediate=1;
			if(n==4) v=(int32_t)w32(wo); else if(n==2) v=(short)w16(wo);
			else if(n==1) v=(signed char)w8(wo); else v=(int32_t)w32(wo); /* 8-byte: low 4 shown */
			*po+=n; *paddr+=n;
			if(relexp(wo, v, "$%s", rel)){ strcpy(out,rel); break; }
			/* a NON-extern reloc on an immediate: the stored value is a
			 * segment-relative address (e.g. of a local data cell), not
			 * a plain constant -- printing it numerically would silently
			 * DROP the relocation on reassembly (found via libsa_conf.o
			 * losing its _devsw-table relocs). Emit symbolically. */
			if(n==4){
				struct rel *r=relat(wo); char *l;
				if(r && !r->ext && (l=relanchor((uint32_t)v,r))!=0){
					sprintf(out,"$%s",l); break;
				}
			}
			if(n==8){
				/* an 8-byte immediate (TYPD's full D_FLOATING bit
				 * pattern, or a TYPQ integer) -- printing "v" above is
				 * only the low 4 raw bytes reinterpreted as a plain
				 * int32, not a correctly-converted value; getting the
				 * VAX word-swapped-longword D_FLOATING layout right
				 * here would need re-deriving it with no verified
				 * reference to check against (unlike the 6-bit
				 * short-literal case, already confirmed correct). Flag
				 * unreproducible so the caller byte-splices the whole
				 * instruction instead -- decode() already advances the
				 * right number of bytes regardless of what's printed
				 * here, so this is display-only in listing mode. */
				OpUnrepro=1;
				sprintf(out,"$%d/*approx, see raw bytes*/", v);
				break;
			}
			OpLitValid=1; OpLitValue=v;
			/* A full n-byte immediate whose value is 0..63: as re-encodes $0..$63
			 * as a 1-byte SHORT LITERAL, never the wider immediate form this
			 * operand used, so the instruction shrinks and every following byte
			 * shifts (vmunix's "mtpr $0,$17" is stored as a long immediate
			 * 8f 00000000 -- from a symbol that linked to 0 -- and as collapses
			 * it to literal 00).  In a linked image (no relocation to force the
			 * width) splice the exact bytes, like the linked PC-relative case.
			 * Objects carry a relocation here (handled symbolically above), so
			 * this never fires for them -- GATE-1 unaffected. */
			if(Asm && !HasReloc && v>=0 && v<=63) OpUnrepro=1;
			sprintf(out,"$%d", v);
		} else sprintf(out,"(%s)+", regname(reg));
		break;
	case 9:
		if(reg==15){			/* *$absolute */
			long wo=*po; uint32_t v=w32(wo); char rel[256], *l;
			struct rel *r9;
			*po+=4; *paddr+=4;
			OpAddrValid=1; OpAddrValue=v;
			if(relexp(wo,(int32_t)v,"*$%s",rel)){ strcpy(out,rel); break; }
			/* symbolic ONLY under a relocation: an absolute operand with
			 * NO reloc is a genuine machine address the linker must NOT
			 * touch (relsrt0.o boot code: "movc3 aend,*$0,(sp)" copying
			 * from physical address 0) -- naming it after whatever
			 * symbol happens to sit at that value would make as emit a
			 * relocation the original never had. When the object has no
			 * relocation info at all (a linked a.out), symbolize freely:
			 * it's for reading, and there is no reloc table to disturb. */
			r9 = relat(wo);
			if(r9 && !r9->ext && (l=relanchor(v,r9))!=0) sprintf(out,"*$%s",l);
			else if(!Asm && !HasReloc && (l=orsynth(v))!=0) sprintf(out,"*$%s",l);
			else sprintf(out,"*$%d", v);
		} else sprintf(out,"*(%s)+", regname(reg));
		break;
	case 10: case 12: case 14: {		/* byte/word/long displacement (or PC-relative) */
		int dn = mode==10?1:mode==12?2:4;
		char sc = dn==1?'b':dn==2?'w':'l';
		long wo=*po; int32_t d; uint32_t targ; char rel[256], *l, fmt[24];
		if(dn==1) d=(signed char)w8(wo); else if(dn==2) d=(short)w16(wo); else d=(int32_t)w32(wo);
		*po+=dn; *paddr+=dn;
		if(reg==15){			/* PC-relative */
			targ = *paddr + d;
			OpAddrValid=1; OpAddrValue=targ;
			if(relexp(wo, targ, "%s", rel)){ strcpy(out,rel); break; }
			/* reassemblable output for a LINKED file (no reloc info): a bare
			 * numeric target is NOT byte-faithful -- as re-derives the
			 * addressing mode and auto-shrinks the displacement to minimal
			 * width, so a compact byte/word PC-relative operand comes back
			 * wider (or narrower), changing the instruction's length and
			 * pushing every following branch target out of range ("Branch
			 * too far").  as won't honor a b^/w^/l^ override on a resolved
			 * constant, so the only byte-exact route is to splice the whole
			 * instruction (OpUnrepro): the listing still shows the mnemonic
			 * for reading, but -a emits the exact original bytes. */
			if(Asm && !HasReloc){ sprintf(out,"%u", targ); OpUnrepro=1; break; }
			/* A byte/word-width PC-relative reference to a target in THIS
			 * object with no relocation on it (a self-relative reference,
			 * e.g. text->text within one section): the readable symbolic
			 * form ("sym") is an AEXP, which as ALWAYS assembles to a LONG
			 * displacement (d124's default -- it never shrinks a bare
			 * expression, forward or backward), inflating the instruction
			 * and cascading every following PC-relative target out of
			 * position.  The literal "<sc>^<d>(pc)" form is an ADISP with
			 * pc as base and the original displacement as a resolved
			 * constant; as encodes it at the minimal fitting width, which
			 * -- since a byte/word encoding is already minimal for its
			 * value -- reproduces the original bytes exactly.  (Guarded to
			 * the unrelocated case: a relocated operand must stay symbolic
			 * or the reloc is dropped.  minwidth==dn guards the rare
			 * non-minimal encoding, which as could not reproduce this way
			 * -- splice it instead.) */
			if(Asm && dn<4 && relat(wo)==0){
				/* d==0 would collapse: as turns "0(pc)" into bare "(pc)"
				 * (mode 6), not a zero-displacement -- splice that case. */
				if(d!=0 && minwidth(d)==dn) sprintf(out,"%c^%d(pc)", sc, d);
				else { sprintf(out,"%u", targ); OpUnrepro=1; }
				break;
			}
			if((l=relanchor(targ,relat(wo)))!=0) strcpy(out,l);
			else sprintf(out,"%u", targ);
		} else {
			/* a register-relative displacement can itself be relocated
			 * (its value is an external symbol's address, e.g. as a
			 * field offset known only at link time), not just a plain
			 * constant -- check before falling back to a raw number.
			 * Either way, force the WIDTH this operand actually used
			 * (b^/w^/l^, this assembler's displacement-size-override
			 * syntax -- see asscan.c's SIZESPEC): as DOES honor it for
			 * an unresolved/relocated expression, but NEVER for an
			 * already-known plain constant (verified directly in
			 * ascode.c's ADISP case) -- for that case it unconditionally
			 * re-derives the minimal fitting size (or collapses a zero
			 * displacement to plain "(reg)" entirely), so flag it
			 * unreproducible via symbolic syntax rather than silently
			 * emit something `as` will re-encode differently (found via
			 * libsa_conf.o's "movl 124(r0),r0", originally long-encoded
			 * but auto-shrunk to byte since 124 fits either way). */
			sprintf((char*)fmt, "%c^%%s(%s)", sc, regname(reg));
			if(relexp(wo, d, (char*)fmt, rel)) strcpy(out,rel);
			else {
				/* NON-extern reloc on the displacement: it's a
				 * segment-relative address, not a constant -- must be
				 * emitted symbolically or the reloc is silently lost
				 * (libsa_conf.o's devsw dispatch, "movl _devsw+4(r0)").
				 * A symbolic (non-XABS) displacement also makes as
				 * honor the b^/w^/l^ width override, so no OpUnrepro. */
				struct rel *r=relat(wo);
				if(dn>=2 && r && !r->ext && (l=relanchor((uint32_t)d,r))!=0)
					sprintf(out,"%c^%s(%s)", sc, l, regname(reg));
				else {
					if(d==0 || minwidth(d)<dn) OpUnrepro=1;
					sprintf(out,"%c^%d(%s)", sc, d, regname(reg));
				}
			}
		}
		break; }
	case 11: case 13: case 15: {		/* displacement deferred */
		int dn = mode==11?1:mode==13?2:4;
		char sc = dn==1?'b':dn==2?'w':'l';
		long wo=*po; int32_t d; uint32_t targ; char rel[256], *l, fmt[24];
		if(dn==1) d=(signed char)w8(wo); else if(dn==2) d=(short)w16(wo); else d=(int32_t)w32(wo);
		*po+=dn; *paddr+=dn;
		if(reg==15){
			targ = *paddr + d;
			if(relexp(wo, targ, "*%s", rel)){ strcpy(out,rel); break; }
			if(Asm && !HasReloc){ sprintf(out,"*%u", targ); OpUnrepro=1; break; }
			if((l=relanchor(targ,relat(wo)))!=0) sprintf(out,"*%s",l);
			else sprintf(out,"*%u", targ);
		} else {
			/* unlike the non-deferred case, a zero displacement here does
			 * NOT collapse to a shorter mode (ascode.c's zero-collapse
			 * special case is explicitly guarded off when the deferred/
			 * star bit is set) -- only the byte/word/long shrink applies. */
			sprintf((char*)fmt, "*%c^%%s(%s)", sc, regname(reg));
			if(relexp(wo, d, (char*)fmt, rel)) strcpy(out,rel);
			else {
				struct rel *r=relat(wo);
				if(dn>=2 && r && !r->ext && (l=relanchor((uint32_t)d,r))!=0)
					sprintf(out,"*%c^%s(%s)", sc, l, regname(reg));
				else {
					if(minwidth(d)<dn) OpUnrepro=1;
					sprintf(out,"*%c^%d(%s)", sc, d, regname(reg));
				}
			}
		}
		break; }
	default:
		sprintf(out,"$%d", spec);	/* mode 0-3 already handled above; safety net */
	}
}

/* ---- instruction decoder ---------------------------------------------------
 * Decode one instruction at file offset o (address addr). Appends the
 * mnemonic+operands to buf. Returns instruction length in bytes. */
static int decode(long o, uint32_t addr, char *buf)
{
	int op = w8(o);
	struct opdef *od;
	long po; uint32_t paddr;
	char args[6][256]; int i;
	int litvalid[6]; int32_t litval[6];
	int addrvalid[6]; uint32_t addrval[6]; int extreloc[6];

	Iaddr = addr;
	CFtype = CF_NEXT; CFtaken=0; CFtarg=0; CFntab=-1; CFcallmask=0; OpUnrepro=0;

	/* 0xFD (ESCD) is the 2-byte escape prefix for the G_floating / H_floating
	 * instruction extension (added 4.1cBSD, standard 4.2+; see as/instrs.esc).
	 * Decode it as opcode 0x100|secondbyte.  0xFE/0xFF (esce/escf) and any
	 * unassigned opcode byte remain a "stop" signal -- seeing one mid-walk is
	 * a strong sign of misalignment (data, not code), far less false-prone
	 * than "the walk stopped soon" (a genuine short leaf routine does too). */
	if(op==0xfd){
		op = 0x100 | w8(o+1); po = o+2; paddr = addr+2;
		od = &Optab[op];
		if(!od->seen) return 0;			/* unassigned ESCD second byte */
	} else if(op==0xff){				/* ESCF: bugw/bugl (FF FE / FF FD) */
		op = 0x200 | w8(o+1); po = o+2; paddr = addr+2;
		od = &Optab[op];
		if(!od->seen) return 0;			/* unassigned ESCF second byte */
	} else {
		po = o+1; paddr = addr+1;
		od = &Optab[op];
		if(!od->seen || op>=0xfd) return 0;
	}

	for(i=0;i<od->nargs;i++){
		int at = od->argt[i], access = at & 0x78, type = at & 7;
		if(access==ACCB){
			long wo=po; int32_t d; int n=tybytes(type); uint32_t targ; char *l;
			if(n==1) d=(signed char)w8(wo); else d=(short)w16(wo);
			po+=n; paddr+=n;
			targ = paddr + d;
			/* a branch target outside the text segment is impossible in
			 * valid code (a branch only ever reaches another instruction) --
			 * so, exactly like the illegal-operand checks below, it is an
			 * unambiguous sign this decode started from the wrong byte.
			 * Return invalid so the walk leaves the region as data rather
			 * than emitting a bogus branch (the empty-target `brb' seen when
			 * a stripped-binary walk strays into a data/padding gap).
			 * Gated to linked images (no relocs): an object's branches are
			 * all in-range, and applying it there would perturb trial_walk's
			 * mask tie-break and the byte-exact object corpus. */
			if(!HasReloc && targ >= Tsize) return 0;
			CFtaken=1; CFtarg=targ;
			if((l=orsynth(targ))!=0) strcpy(args[i], l);
			else sprintf(args[i],"%u", targ);
			litvalid[i]=0; addrvalid[i]=0; extreloc[i]=0;
		} else {
			fmtoperand(access, type, &po, &paddr, args[i]);
			litvalid[i]=OpLitValid; litval[i]=OpLitValue;
			addrvalid[i]=OpAddrValid; addrval[i]=OpAddrValue;
			extreloc[i]=OpExtReloc;
			/* a short literal can NEVER be a write-class (ACCW/ACCM)
			 * operand -- as itself hard-rejects this at assemble time
			 * ("arg N, modifying a constant", see ascode.c's own check
			 * on ACCM>>3/ACCW>>3) -- so no valid VAX program can ever
			 * contain it. Landing on one here is an unambiguous sign
			 * this decode started from the wrong byte, not a stylistic
			 * choice; treat it exactly like an unassigned opcode.
			 * Found via libnm_atan.o's "satan": an EXTERNAL symbol
			 * (nm shows it uppercase-external despite the
			 * lowercase-looking name) reached via bsbb rather than
			 * calls/callg -- the same jsb-style-external-routine
			 * pattern as locore.o's Fuword/Setrq/etc, but one
			 * trial_walk's plain invalid-opcode check didn't catch,
			 * since the wrong alignment here decoded to something
			 * syntactically valid, just semantically illegal. This
			 * check generalizes much better than a per-file name list:
			 * it makes trial_walk's existing "bad" signal fire for
			 * this whole class automatically, everywhere. */
			if(litvalid[i] && (access & ACCW)) return 0;
			/* likewise, short-literal/$immediate modes are illegal for
			 * an ADDRESS-class operand ("arg N, addressing an immediate
			 * operand") -- found via sys/stand srt0.o, where a misaligned
			 * decode produced "crc $0,..." (crc's arg 1 is ACCA) */
			if(OpImmediate && (access & ACCA)) return 0;
			/* indexing a short-literal/$immediate base is illegal
			 * ("arg N, indexing a constant" -- as rejects it in ascode.c);
			 * seeing it is another proof of a misaligned decode (found via
			 * cifplot's strayed stripped-binary walk: "extzv ...,$0[r10],..."). */
			if(OpImmediate && OpIndexed) return 0;
			/* taking the ADDRESS of a register is illegal ("arg N,
			 * addressing a register" -- movaX/pushaX Rn); another
			 * misaligned-decode proof (found via 4.4's old/rogue main.obj). */
			if(OpRegMode && (access & ACCA)) return 0;
		}
	}

	/* control-flow classification, by opcode byte. jmp/jsb/calls/callg's
	 * target is whichever specific operand's resolved address (set above
	 * in addrvalid[]/addrval[], from an ordinary ACCA/PC-relative decode --
	 * NOT automatically a branch, since the very same addressing mode is
	 * used for plain data references too) is promoted to a real
	 * control-flow target here, by opcode. An externally-relocated operand
	 * (extreloc[i]) is excluded even when addrvalid[i]: an unresolved
	 * external reference's raw stored bytes are just a placeholder (often
	 * literally 0) filled in later by the linker, not a real address in
	 * THIS file -- treating it as one and walking/masking "near" it
	 * corrupts whatever real code happens to sit at that coincidental
	 * offset. Found via locore.o's interrupt-vector handlers, all of which
	 * end in "pushab msg; calls $1,_panic" -- panic() lives in a different
	 * compiled object, so its call is always externally relocated, and the
	 * bogus "target" (computed from the placeholder zero) landed on and
	 * scrambled whatever code came right after in the same file. */
	switch(op){
	case 0x00:					/* halt */
	case 0x02: case 0x04: case 0x05:		/* rei/ret/rsb */
		CFtype=CF_STOP; break;
	case 0x17:					/* jmp: operand 0; target only if statically known */
		if(addrvalid[0] && !extreloc[0]){ CFtaken=1; CFtarg=addrval[0]; }
		CFtype = CFtaken ? CF_JUMP : CF_STOP; break;
	case 0x16: case 0x10: case 0x30:		/* jsb/bsbb/bsbw: operand 0 */
		if(addrvalid[0] && !extreloc[0]){ CFtaken=1; CFtarg=addrval[0]; }
		CFtype = CF_CALL; break;
	case 0xfa: case 0xfb:				/* callg/calls: target is last operand */
		if(od->nargs>0 && addrvalid[od->nargs-1] && !extreloc[od->nargs-1]){
			CFtaken=1; CFtarg=addrval[od->nargs-1]; CFcallmask=1;
		}
		/* panic() is the kernel's well-known noreturn call -- it halts
		 * the system rather than returning, so unlike an ordinary call
		 * there's no real code right after it to fall through into.
		 * Found via locore.o's hand-written interrupt-vector trap
		 * handlers, which all end in "pushab msg; calls $1,_panic"
		 * immediately followed by alignment padding to the next vector
		 * -- treating the call as a normal fallthrough walked into and
		 * mis-decoded that padding as garbage instructions. */
		CFtype = (od->nargs>0 && !strcmp(args[od->nargs-1],"_panic")) ? CF_STOP : CF_CALL;
		break;
	case 0x11: case 0x31:				/* brb/brw: unconditional */
		CFtype = CF_JUMP; break;
	case 0x8f: case 0xaf: case 0xcf:		/* caseb/casew/casel */
		CFtype = CF_CASE;
		/* table is (limit+1) word displacements right after the
		 * instruction -- one per selector value 0..limit ("selector -
		 * base" out of that range just falls through, no table entry
		 * for it). limit is operand 2 (0-based). If it's not a
		 * statically-known literal, CFntab stays -1 and the caller
		 * must fall back to treating what follows as plain data. */
		if(litvalid[2]) CFntab = litval[2]+1;
		break;
	case 0x12: case 0x13: case 0x14: case 0x15:	/* bnequ/beql/bgtr/bleq */
	case 0x18: case 0x19: case 0x1a: case 0x1b:	/* bgeq/blss/bgtru/blequ */
	case 0x1c: case 0x1d: case 0x1e: case 0x1f:	/* bvc/bvs/bgequ/bcs */
	case 0xf4: case 0xf5:				/* sobgeq/sobgtr */
	case 0xf2: case 0xf3:				/* aoblss/aobleq */
	case 0x9d: case 0x6f: case 0x4f: case 0xf1: case 0x3d:	/* acbb/acbd/acbf/acbl/acbw */
	case 0xe0: case 0xe1: case 0xe2: case 0xe3:	/* bbs/bbc/bbss/bbcs */
	case 0xe4: case 0xe5: case 0xe6: case 0xe7:	/* bbsc/bbcc/bbssi/bbcci */
	case 0xe8: case 0xe9:				/* blbs/blbc */
		CFtype=CF_COND; break;
	}
	sprintf(buf, "%s", od->name);
	if(od->nargs){
		char *p=buf+strlen(buf); *p++='\t';
		for(i=0;i<od->nargs;i++){
			if(i) *p++=',';
			strcpy(p, args[i]); p+=strlen(args[i]);
		}
		*p=0;
	}
	return po-o;
}

/* ---- symbol table ----------------------------------------------------------
 * nlist_disk (12 bytes) + a string table (a 4-byte total-size prefix,
 * followed by NUL-terminated names; n_strx==0 means no name, else it's a
 * byte offset from the start of the string table block). */
static void readsyms(long symoff, uint32_t symsize, long stroff, long objend)
{
	int i, esz, n;
	/* Pre-4.0 (VAX 32V/3BSD) objects use a 16-byte nlist with the name
	 * stored INLINE in an 8-char field (null-padded, truncated) and NO
	 * string table -- the symtab is the last thing in the OBJECT.  The
	 * 12-byte string-table nlist arrived in 4.0BSD (its own /lib/crt0.o is
	 * already new-format; 3BSD's are old); only the old/lib relics are old.
	 * 4.0+ uses a 12-byte nlist whose first word is a string-table offset,
	 * with the string table following.  Detect the old layout by the absence
	 * of a string table (nothing, or <4 bytes -- the strtab length word --
	 * after the symtab) combined with a symtab size divisible by 16.
	 *
	 * `objend' is the end of THIS object, not the file: for an archive member
	 * the next member follows the symtab, so testing against the whole file's
	 * FLEN read every non-last 32V/3BSD member's 16-byte inline symtab as the
	 * 12-byte string-table form -- garbage names and a wrong text boundary. */
	int old = symsize>0 && (objend-(symoff+(long)symsize))<4 && symsize%16==0;
	esz = old ? 16 : 12;
	n = symsize/esz;
	free(Sym);
	Sym = xmalloc((n+1)*sizeof(struct sym)); NSym=0;
	for(i=0;i<n;i++){
		long r = symoff+i*esz;
		uint32_t type, value;
		if(r+esz>FLEN) break;
		if(old){
			char nm[9]; int j;
			for(j=0;j<8 && F[r+j]; j++) nm[j]=F[r+j];
			nm[j]='\0';
			type = w8(r+8);			/* name[8], type, other, desc[2] */
			value = w32(r+12);
			Sym[NSym].name = strdup(nm);	/* inline name isn't NUL-terminated in F */
		} else {
			int32_t strx = (int32_t)w32(r); long nameoff;
			type = w8(r+4);
			value = w32(r+8);
			nameoff = stroff+strx;
			/* strx is untrusted: a negative one made &F[nameoff] read
			 * before the image, and a name near the end of an object
			 * with no trailing NUL had none.  F is NUL-terminated at
			 * FLEN, so copy at most DAS_MAXSYM bytes (stopping at that
			 * NUL) into a bounded C string -- also capping the length
			 * so the fixed operand/label buffers cannot be overrun. */
			if(strx && nameoff>=0 && nameoff<FLEN){
				char *nm=xmalloc(DAS_MAXSYM+1); long k=0;
				while(k<DAS_MAXSYM && F[nameoff+k]){ nm[k]=(char)F[nameoff+k]; k++; }
				nm[k]='\0'; Sym[NSym].name=nm;
			} else Sym[NSym].name="";
		}
		Sym[NSym].type = type;
		Sym[NSym].value = value;
		NSym++;
	}
}

/* emit every label defined at `addr' in segment `seg'.
 *
 * LabelDone/AuxDone: each label definition line must go out exactly ONCE per
 * generated file -- data-section content can be emitted in chunks whose
 * boundary addresses get visited by more than one disasm_data call (a chunk's
 * start is the previous chunk's end), and a duplicated "name:" line is a
 * redefinition error. Reset per output pass (see do_object).
 *
 * LabelSuppressAddr/Idx: while emitting the data chunk owned by symtab entry
 * I, labels at the chunk's own address with symtab index > I are withheld --
 * they belong to LATER walk positions (locore's eSysmap/_Syssize/_cpu: three
 * same-address/adjacent entries interleaved with a .set directive, so the
 * later labels must come out AFTER the directive line, from their own walk
 * steps). Only the boundary address is filtered; interior labels of any
 * index print normally (suppressing those would lose their definitions). */
static char *LabelDone;
/* AuxDone declared with AuxSet above (dynamic) */
static uint32_t LabelSuppressAddr = 0xffffffff;
static int LabelSuppressIdx;
/* a name usable as an assembler symbol: identifier-start then identifier chars.
 * A LINKED symtab can carry names this assembler's scanner can't tokenize --
 * ld's own arguments ("-ldbm"), or Franz Lisp routine names with hyphens
 * ("read-in-lisprc-file") -- which must never be emitted as a label or .globl
 * (as rejects them outright). Reassemblable operands are numeric for linked
 * files, so such symbols are never referenced and dropping them is lossless. */
static int is_ident(const char *s)
{
	int c = s[0];
	if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='_'||c=='.')) return 0;
	for(s++; *s; s++){
		c = *s;
		/* '$' is an ALPHA (identifier) char in as's scanner (asscan.c
		 * charsets[]: "dollar is an alpha character") -- VMS-style library
		 * names like "libm$dsqrt_r5" use it.  Accept it only as a NON-leading
		 * char: a leading '$' in operand position is as's immediate prefix,
		 * so das must not emit "bneq $sym" (it would parse as an immediate). */
		if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='.'||c=='$'))
			return 0;
	}
	return 1;
}
static void labels(uint32_t addr, int seg, FILE *out)
{
	int i;
	for(i=0;i<NSym;i++){
		if(Sym[i].value!=addr || BASETYPE(Sym[i].type)!=seg || !Sym[i].name[0]) continue;
		if(LabelDone && LabelDone[i]) continue;
		if(addr==LabelSuppressAddr && i>LabelSuppressIdx) continue;
		/* a linked file's symtab records names as's scanner can't tokenize
		 * (ld's args "-ldbm", Lisp "read-in-lisprc-file"); never a label */
		if(Asm && !is_ident(Sym[i].name)) continue;
		/* a LINKED file's symtab can legally carry the same local name
		 * several times (each input object's own "_sccsid" static);
		 * only the first can be a label definition in one .s -- and
		 * with reassemblable-mode operands numeric for linked files,
		 * the later ones' names are never referenced anyway */
		if(Asm && !HasReloc){
			int j, dup=0;
			for(j=0;j<i;j++)
				if(Sym[j].name[0] && !strcmp(Sym[j].name,Sym[i].name)){ dup=1; break; }
			if(dup) continue;
		}
		if(Objd) fprintf(out, "\n%08x <%s>:\n", addr, Sym[i].name);
		else     fprintf(out, "%s:\n", Sym[i].name);
		if(LabelDone) LabelDone[i]=1;
	}
	if(in_aux(addr) && segof(addr)==seg){
		for(i=0;i<NAuxSet;i++)
			if(AuxSet[i]==addr){
				if(!AuxDone[i]){
					if(Objd) fprintf(out, "\n%08x <%s>:\n", addr, synthname(addr));
					else     fprintf(out, "%s:\n", synthname(addr));
					AuxDone[i]=1;
				}
				return;
			}
	}
}
static int haslabel(uint32_t addr, int seg)
{
	int i;
	for(i=0;i<NSym;i++)
		if(Sym[i].value==addr && BASETYPE(Sym[i].type)==seg && Sym[i].name[0]) return 1;
	return 0;
}

/* ---- control-flow (recursive-descent) code/data map -----------------------
 * A linear sweep mis-decodes embedded data (case-instruction jump tables, an
 * odd byte value that happens to look like an opcode) as instructions. Walk
 * the actual control flow from every defined text symbol -- skipping the
 * 2-byte procedure entry mask `calls'/`callg' read automatically, which is a
 * DATA word, not an instruction, at every C function's entry point -- to
 * mark which bytes are reachable as code; the rest is data. */
static unsigned char *Mark;	/* per text byte: 0 unseen, 1 instr-start, 2 seen */
static unsigned char *Targ;	/* per text byte: a branch/jsb/case target lands here */

/* Trial-decode up to maxsteps instructions from `start' without touching any
 * global walk state (decode() itself has no side effects on Mark/Targ). Used
 * to disambiguate whether an external text symbol's entry has a calls/callg
 * 2-byte mask or not: almost every external symbol in this toolchain's
 * C-compiled kernel does (only a handful of 4.1BSD locore.s's hand-tuned
 * leaf routines -- "massaged by asm.sed to jsb's" per its own comments --
 * don't), so this is only ever consulted to break that specific tie, not as
 * the primary signal.
 *
 * *bad reports whether the walk ran into a genuinely invalid opcode (or ran
 * off the end of .text) before stopping naturally -- that's the ONLY signal
 * trustworthy enough to act on here. Two things that look tempting but are
 * NOT reliable, both found the hard way by testing against the full kernel
 * corpus: (1) raw step count -- VAX opcode space is dense enough that a
 * misaligned decode routinely keeps producing syntactically-valid-but-wrong
 * instructions for many steps; (2) "stopped cleanly soon" -- an ordinary
 * entry mask's low byte is very often 0x00-0x05, which a *wrong*,
 * mask-skipped-too-few-bytes reading misdecodes as an immediate
 * halt/rei/ret/rsb, i.e. a spurious "clean stop after 1 instruction" --
 * this alone caused 509 of 650 external symbols in the corpus to wrongly
 * prefer "no mask" when first tried. */
static int trial_walk(long tbase, uint32_t start, uint32_t a1, int maxsteps, int *bad)
{
	uint32_t pc=start; char buf[512]; int steps=0;
	*bad=0;
	while(steps<maxsteps && pc<a1){
		int len=decode(tbase+pc, pc, buf);
		if(len<1){ *bad=1; break; }
		if(pc+len>a1){ *bad=1; break; }
		steps++;
		pc+=len;
		/* CF_CASE stops the trial too: the jump table right after the
		 * case instruction is data, and blindly decoding into it makes
		 * a perfectly VALID alignment look "bad". This mattered: mem.o's
		 * _mmread starts movzbl+casel, so the correct (mask-skipped)
		 * trial ran into the table and flagged bad, the WRONG no-mask
		 * trial decoded the mask byte 0x00 as a clean 1-instruction
		 * "halt" -- and the whole function body was left unreached
		 * (still content-faithful via the .byte dump, which is why only
		 * the reloc-kind bytes ever revealed it). */
		if(CFtype==CF_STOP || CFtype==CF_JUMP || CFtype==CF_CASE) break;
	}
	return steps;
}

/* A handful of 4.1BSD locore.s leaf routines are, by their own source
 * comments, "massaged to jsb by asm.sed" -- hand-tuned to the lightweight
 * jsb calling convention (arguments in registers, no entry mask) despite
 * being external/global symbols, unlike every other C-callable function in
 * this entire toolchain's kernel (which is always calls/callg). This is
 * NOT a general disassembly heuristic -- no static per-instruction test can
 * reliably tell these apart from a real masked function (a real mask's low
 * byte is very often 0x00-0x05, which happens to decode as an immediate
 * halt/rei/ret/rsb, indistinguishable from a genuine one-instruction jsb
 * leaf routine -- see trial_walk's comment for the full story of why that
 * was tried and abandoned). This is specific, verified knowledge about
 * exactly which symbols in 4.1BSD's own sys/locore.s need it, confirmed by
 * decoding each one both ways and comparing against the real source. */
static const char *NoMaskSyms[] = {
	"_Fuword","_Fubyte","_Suword","_Subyte","_Copyin","_Copyout",
	"_Setjmp","_Longjmp","_Setrq","_Remrq","_Swtch","_Resume","_dzdma", 0
};
/* Separately: every SCB (System Control Block) exception/interrupt vector
 * in 4.1BSD's locore.s is declared via the SCBVEC() macro, which always
 * names it "_X<name>". Unlike the jsb-massaged routines above, this ISN'T
 * a per-symbol special case -- it's an architectural fact: the VAX CPU
 * dispatches a hardware exception/interrupt as a raw "PC := vector"
 * transfer, never reading an automatic register-save mask the way
 * calls/callg does. What looks like a mask on some of these vectors (e.g.
 * bytes 0xbb,0x3f) is really their own first real instruction, "pushr
 * $0x3f" -- which is coincidentally also 2 bytes long, so wrongly
 * mask-skipping it happens to still land correctly on the SECOND real
 * instruction, silently swallowing only the pushr itself. That coincidence
 * breaks down entirely for vectors whose first instruction isn't 2 bytes
 * (e.g. _Xtransflt's 3-byte "bitl $1,(sp)+"), misaligning everything after.
 * Checked: no symbol anywhere else in this toolchain's entire kernel
 * corpus starts with "_X". */
static int is_nomask_sym(const char *name)
{
	int i;
	if(name[0]=='_' && name[1]=='X' && name[2]) return 1;
	for(i=0;NoMaskSyms[i];i++) if(!strcmp(name,NoMaskSyms[i])) return 1;
	return 0;
}

/* case-instruction jump tables found by the walk, for symbolic re-emission:
 * a table entry is a word displacement targ-tabstart, and emitting it as
 * ".word <target>-<tabstart>" (labels via orsynth, synthetic LL if unnamed)
 * instead of raw bytes both reads better and -- crucially -- MENTIONS each
 * target label at the table's stream position, exactly where the original
 * .s mentioned it, so case-arm labels get their original symtab slots
 * (machdep.o's "bad", libnm sin.s's qda..qdd are referenced ONLY from case
 * tables; raw .byte table dumps gave them no mention at all). */
static struct { uint32_t start; int n; } Casetab[512];
static int NCasetab;

static void markcode(long tbase, uint32_t a1, uint32_t entry, int linked)
{
	uint32_t *q; int qn=0, qi=0, i, qmax;
	char buf[512];
	unsigned char *symb;
	NCasetab=0;
	if(a1==0 || !Mark || !Targ) return;
	qmax = a1+NSym+256;
	q = malloc(sizeof(uint32_t)*qmax);
	/* text-symbol boundary bitmap: a defined text symbol is always an
	 * instruction boundary, so no real instruction may span one.  A decode
	 * that does is a misalignment -- das strayed into embedded .text data
	 * (lisp's float constants decode as a "polyf" that overruns _qnewdoub).
	 * Treated as a straddle below, LINKED images only: an object is
	 * guided by relocations and the old-format crt0/mcrt0 have text symbols
	 * this would wrongly trip, whereas the data-stray-into-.text problem is a
	 * reloc-free linked-image phenomenon (lisp/liszt). */
	symb = calloc(a1?a1:1, 1);
	for(i=0;i<NSym;i++)
		if(BASETYPE(Sym[i].type)==N_TEXT && Sym[i].value<a1) symb[Sym[i].value]=1;
	for(i=0;i<NSym;i++){		/* seeds: EXTERNAL defined text symbols */
		if(BASETYPE(Sym[i].type)==N_TEXT && ISEXT(Sym[i].type)
		   && Sym[i].value+2<=a1 && qn<qmax){
			/* External text symbols are C-callable function entries --
			 * always reached via calls/callg, which reads a 2-byte
			 * register-save mask (data, not an instruction) right at
			 * the entry address. A LOCAL text symbol is deliberately
			 * NOT seeded here: it's either a genuine internal code
			 * label -- which needs no separate seed, since whatever
			 * branch/jsb/calls instruction targets it will discover
			 * and correctly mark it via the CFtaken/CFtarg path below
			 * (calls/callg targets get the same mask-skip treatment
			 * right there) -- or it's a DATA label inside .text, e.g.
			 * 4.1BSD locore.s's "set3: .asciz \"setrq\"" (an embedded
			 * panic-message string, referenced only by a pushab that
			 * takes its address, never branched to). Seeding every
			 * local text symbol as a code entry point -- tried and
			 * reverted -- mis-decoded exactly that string as
			 * instructions. */
			uint32_t s=Sym[i].value;
			int badn, badm;
			/* Tie-break mask-vs-no-mask: default to assuming a mask (right
			 * for ordinary calls/callg-compiled functions -- the vast
			 * majority) and only override to no-mask if decoding WITH the
			 * assumed mask runs into a genuinely invalid/reserved opcode
			 * while decoding WITHOUT it doesn't -- see trial_walk's
			 * comment for why weaker signals (step count, "stopped soon")
			 * were tried and are not safe to use here. */
			trial_walk(tbase,s,a1,16,&badn);
			trial_walk(tbase,s+2,a1,16,&badm);
			if((badm && !badn) || is_nomask_sym(Sym[i].name)){
				q[qn++]=s;
			} else {
				Mark[s]=2; if(s+1<a1) Mark[s+1]=2;	/* entry mask word: data */
				q[qn++]=s+2;
			}
		}
	}
	/* seed the program entry point of a genuinely STRIPPED linked image.
	 * Gated: linked (executables only -- a relocatable .o has a meaningless
	 * a_entry of 0, so the object corpus is untouched), NSym==0 (only a truly
	 * stripped image; a symbol-bearing linked image -- incl. a bias-normalized
	 * kernel -- is seeded from its symbols, and the entry seed would perturb
	 * its disassembly), and Mark==0 (entry not already covered).  Same
	 * mask-vs-no-mask tie-break as an external text symbol. */
	if(linked && NSym==0 && entry+2<=a1 && Mark[entry]==0){
		int badn, badm;
		trial_walk(tbase, entry, a1, 16, &badn);
		trial_walk(tbase, entry+2, a1, 16, &badm);
		if(badm && !badn){ q[qn++]=entry; }
		else { Mark[entry]=2; if(entry+1<a1) Mark[entry+1]=2; q[qn++]=entry+2; }
	}
	/* seeds: absolute text pointers -- a word relocated against the text
	 * segment but NOT pc-relative holds the address of a code block (a
	 * case-table entry or function-pointer), reached only via a computed
	 * jump we cannot follow statically. Scan both text and data.
	 *
	 * Note: a non-extern relocation's symnum is a segment code that this
	 * assembler doesn't always encode as the bare N_TEXT/N_DATA/N_BSS
	 * value -- see disasm_data's non-extern branch, found via a
	 * round-trip idempotency check, for the real instance of this. An
	 * equivalent relaxation was tried HERE too (accepting N_TEXT|1) but
	 * reverted: it wrongly matched something else and corrupted
	 * locore.o's _Xmachcheck decode. This seeding path doesn't actually
	 * need it (no observed case requires it), so left as exact match. */
	if(HasReloc){
		for(i=0;i<NTrel;i++)
			if(!Trel[i].ext && !Trel[i].pcrel && Trel[i].symnum==N_TEXT){
				uint32_t v=w32(Tbase+Trel[i].addr);
				if(v<a1 && qn<qmax){ Targ[v]=1; if(qn<qmax) q[qn++]=v; }
			}
		for(i=0;i<NDrel;i++)
			if(!Drel[i].ext && !Drel[i].pcrel && Drel[i].symnum==N_TEXT){
				uint32_t v=w32(Dbase+Drel[i].addr);
				if(v<a1 && qn<qmax){ Targ[v]=1; if(qn<qmax) q[qn++]=v; }
			}
	}
	if(qn==0 && a1>0 && qn<qmax) q[qn++]=0;	/* stripped: fall back to text start */

	while(qi<qn){
		uint32_t pc=q[qi++];
		while(pc<a1 && Mark[pc]==0){
			int len, k, straddle=0;
			struct rel *r = relat(tbase+pc);
			if(r){	/* relocated inline data at what would be an opcode byte */
				Mark[pc]=2; if(pc+1<a1) Mark[pc+1]=2;
				pc+=2; continue;
			}
			len=decode(tbase+pc, pc, buf);
			if(len<1) break;	/* unassigned opcode: not real code -- leave unreached */
			if(pc+len>a1) break;
			for(k=1;k<len;k++) if(pc+k<a1 && (Mark[pc+k]==1 || Targ[pc+k] || (linked && symb[pc+k]))){ straddle=1; break; }
			if(straddle){ Mark[pc]=2; pc+=1; continue; }
			Mark[pc]=1;
			for(k=1;k<len && pc+k<a1;k++) Mark[pc+k]=2;
			if(CFtaken && CFtarg<a1){
				/* a calls/callg target -- even an unnamed one reached only
				 * via a computed PC-relative operand, e.g. 4.1BSD's classic
				 * "sigcode: calls $3,1(pc)" signal-trampoline trick, where
				 * the call target IS the very next word and doubles as
				 * that word's own entry mask -- always has the same 2-byte
				 * register-save mask a named function symbol has. Mark
				 * still labels CFtarg itself (that's the address the
				 * operand text names); the walk resumes 2 bytes later. */
				Targ[CFtarg]=1;
				if(CFcallmask && CFtarg+2<=a1){
					Mark[CFtarg]=2; if(CFtarg+1<a1) Mark[CFtarg+1]=2;
					if(qn<qmax) q[qn++]=CFtarg+2;
				} else if(qn<qmax) q[qn++]=CFtarg;
			}
			if(CFtype==CF_CASE){
				/* the table of (limit+1) word pc-relative displacements
				 * follows immediately. Each in-range entry's target is
				 * relative to the START of the table (the address right
				 * after case's own operands, i.e. entry[0]'s address) --
				 * NOT the address after the whole table, despite that
				 * being the commonly-misremembered convention. Confirmed
				 * against real 4.1BSD ts.o: with a table-start base,
				 * casel r0,$0,$7's entry 0 (displacement 18) lands
				 * exactly on "movl -12(fp),r9; movl $1,-8(fp)", a
				 * byte-perfect match for tsioctl()'s "callcount =
				 * mtop.mt_count; fcount = 1;" (the MTWEOF arm) -- while
				 * a table-end base lands mid-instruction into garbage.
				 * The out-of-range fallthrough (selector > limit) does
				 * skip the whole table, landing at tabend as before. */
				uint32_t tabpc=pc+len, tabstart=tabpc, tabend, j;
				if(CFntab>0){
					/* The table may be SHORTER than the architectural
					 * limit+1 when the program never dispatches the top
					 * selector values: sys/stand srt0.o writes only 3
					 * entries for "casel _cpu,$1,$3" with code starting
					 * immediately after -- its own entries TARGET the
					 * address right past the third word, proving where
					 * the table really ends. Clamp: any entry target
					 * landing inside the architectural span truncates
					 * the table there. (No-op for every base=0 compiler
					 * table, whose targets all lie past the full span.) */
					tabend = tabpc + CFntab*2;
					for(j=0;j<(uint32_t)CFntab;j++){
						uint32_t ep=tabstart+j*2; int16_t d; uint32_t targ;
						if(ep>=tabend || ep+1>=a1) break;
						d=(int16_t)w16(tbase+ep);
						targ=tabstart+d;
						if(targ>tabstart && targ<tabend) tabend=targ;
					}
					if(NCasetab<(int)(sizeof(Casetab)/sizeof(Casetab[0]))){
						Casetab[NCasetab].start=tabstart;
						Casetab[NCasetab].n=(tabend-tabstart)/2;
						NCasetab++;
					}
					while(tabpc<tabend && tabpc+1<a1){
						int16_t d=(int16_t)w16(tbase+tabpc);
						uint32_t targ=tabstart+d;
						Mark[tabpc]=2; if(tabpc+1<a1) Mark[tabpc+1]=2;
						if(targ<a1){ Targ[targ]=1; if(qn<qmax) q[qn++]=targ; }
						tabpc+=2;
					}
					pc=tabend; continue;
				}
				break;	/* unknown table size: stop, leave the rest as data */
			}
			if(CFtype==CF_JUMP || CFtype==CF_STOP) break;
			pc+=len;
		}
		/* recovery: an unreached LOCAL text symbol whose extent contains a
		 * PC-RELATIVE relocation is real code, reached only through a
		 * mechanism the walk can't follow (an address taken with movab and
		 * jumped to indirectly -- e.g. libjobs' unwind blobs, installed as
		 * handlers via "movab unw1,16(fp)"). The pcrel-reloc requirement is
		 * the load-bearing guard: embedded DATA in text -- strings, jump
		 * tables -- never carries pcrel relocs (that's the same signal the
		 * PDP-11 das used for gap recovery), so panic-message strings et al
		 * stay data. Trial-decode gates it further. Locals only: externals
		 * are always seeded up front. Runs when the queue drains; anything
		 * it seeds is walked by the outer loop as usual. */
		if(qi>=qn){
			/* candidate starts: the beginning of every maximal unreached
			 * run, splitting runs at label boundaries (real or synthetic)
			 * so a labeled string blob and the code after it are judged
			 * separately. This subsumes labeled blobs (libjobs' unw1),
			 * synthetic-labeled ones (libpc GOTO.s's LL27, named only by
			 * a computed movaf operand), and completely UNLABELED ones
			 * (locore's post-rei fragments, reachable only through
			 * context switches the walk can't follow). */
			uint32_t s=0;
			int seeded=0;
			while(s<a1 && !seeded){
				uint32_t e; int j, haspcrel=0, bad;
				if(Mark[s]!=0){ s++; continue; }
				e=s+1;
				while(e<a1 && Mark[e]==0 && !haslabel(e,N_TEXT)
				      && !(in_aux(e) && segof(e)==N_TEXT)) e++;
				for(j=0;j<NTrel;j++)
					if(Trel[j].pcrel && Trel[j].addr>=s && Trel[j].addr<e){ haspcrel=1; break; }
				if(haspcrel){
					trial_walk(tbase,s,a1,64,&bad);
					if(!bad && qn<qmax){ q[qn++]=s; seeded=1; break; }
				}
				s=e;
			}
		}
	}
	free(q); free(symb);
}

/* ---- code assembled into the DATA segment ---------------------------------
 * locore.s's UNIBUS interrupt "vector catcher" is a table of little
 * pushl/brw stubs the hardware dispatches into directly -- executable code
 * that LIVES in .data. Their pc-relative operand relocations are the only
 * pcrel relocs that can exist in a data segment (no data directive can
 * produce one), so, exactly like the text gap recovery above, a pcrel data
 * reloc is a certain sign of instructions. DMark mirrors Mark for the data
 * segment (indexed by addr-Daddr); disasm_data emits DMark==1 positions as
 * instructions, which both reads correctly and -- the real point --
 * regenerates the pcrel relocations that a raw .long dump silently drops. */
static unsigned char *DMark;

static void markdata(void)
{
	long vbase = Dbase - Daddr;	/* file offset of unified address 0 */
	uint32_t dend = Daddr + Dsize;
	uint32_t *q; int qn=0, qi=0, qmax;
	char buf[512];
	if(Dsize==0 || !DMark) return;
	qmax = Dsize + 64;
	q = malloc(sizeof(uint32_t)*qmax);
	for(;;){
		while(qi<qn){
			uint32_t pc=q[qi++];
			while(pc>=Daddr && pc<dend && DMark[pc-Daddr]==0){
				int len, k, straddle=0;
				if(relat(vbase+pc)) break;	/* reloc at opcode byte: data */
				len=decode(vbase+pc, pc, buf);
				if(len<1) break;
				if(pc+len>dend) break;
				for(k=1;k<len;k++) if(DMark[pc+k-Daddr]==1){ straddle=1; break; }
				if(straddle) break;
				DMark[pc-Daddr]=1;
				for(k=1;k<len;k++) DMark[pc+k-Daddr]=2;
				if(CFtaken && CFtarg>=Daddr && CFtarg<dend && qn<qmax)
					q[qn++]=CFtarg;	/* branches within the data code */
				if(CFtype==CF_CASE){
					/* same table geometry and short-table clamp as the
					 * text walk (found live in sys/stand srt0.o's
					 * data-resident boot code: "casel _cpu,$1,$3" with
					 * only 3 real entries, dispatching on CPU type) */
					uint32_t tabpc=pc+len, tabstart=tabpc, tabend, j;
					if(CFntab>0){
						tabend = tabpc + CFntab*2;
						for(j=0;j<(uint32_t)CFntab;j++){
							uint32_t ep=tabstart+j*2; int16_t dsp; uint32_t targ;
							if(ep>=tabend || ep+1>=dend) break;
							dsp=(int16_t)w16(vbase+ep);
							targ=tabstart+dsp;
							if(targ>tabstart && targ<tabend) tabend=targ;
						}
						if(NCasetab<(int)(sizeof(Casetab)/sizeof(Casetab[0]))){
							Casetab[NCasetab].start=tabstart;
							Casetab[NCasetab].n=(tabend-tabstart)/2;
							NCasetab++;
						}
						while(tabpc<tabend && tabpc+1<dend){
							int16_t dsp=(int16_t)w16(vbase+tabpc);
							uint32_t targ=tabstart+dsp;
							DMark[tabpc-Daddr]=2;
							if(tabpc+1<dend) DMark[tabpc+1-Daddr]=2;
							if(targ>=Daddr && targ<dend && qn<qmax) q[qn++]=targ;
							tabpc+=2;
						}
						pc=tabend; continue;
					}
					break;
				}
				if(CFtype==CF_JUMP || CFtype==CF_STOP) break;
				pc+=len;
			}
		}
		/* recovery seeding: unreached data runs containing a pcrel reloc */
		{
			uint32_t s=Daddr; int seeded=0;
			while(s<dend && !seeded){
				uint32_t e; int j, has=0, bad;
				if(DMark[s-Daddr]!=0){ s++; continue; }
				e=s+1;
				while(e<dend && DMark[e-Daddr]==0 && !haslabel(e,N_DATA)
				      && !(in_aux(e) && segof(e)==N_DATA)) e++;
				for(j=0;j<NDrel;j++)
					if(Drel[j].pcrel && Drel[j].addr+Daddr>=s && Drel[j].addr+Daddr<e){ has=1; break; }
				if(has){
					trial_walk(vbase,s,dend,64,&bad);
					if(!bad && qn<qmax){ q[qn++]=s; seeded=1; break; }
				}
				s=e;
			}
			if(!seeded) break;
		}
	}
	free(q);
}

/* ---- listing generation ---------------------------------------------------
 * disassemble the text in address range [a0,a1); tbase = file offset of
 * address 0 of the text segment. */
static void disasm_text(long tbase, uint32_t a0, uint32_t a1, FILE *out)
{
	uint32_t addr=a0;
	char buf[512];
	while(addr<a1){
		int len, i;
		struct rel *r;
		labels(addr, N_TEXT, out);
		/* a case-instruction jump table: emit symbolically (see Casetab).
		 * Anchors must be EXACT labels -- a nearest+offset form like
		 * "_f+220-_f+125" mis-evaluates (this grammar has no parentheses
		 * and applies +/- left to right, so the second offset ADDS), which
		 * shifted every entry by twice the base offset. A synthetic LL
		 * label costs nothing (invisible in the output symtab). */
		{
			int ct;
			for(ct=0;ct<NCasetab;ct++) if(Casetab[ct].start==addr) break;
			if(ct<NCasetab && Casetab[ct].n>0 && addr+(uint32_t)Casetab[ct].n*2<=a1){
				char tb[256], te[256];
				uint32_t ts=Casetab[ct].start;
				char *l=labelat(ts,N_TEXT);
				if(!l){ add_aux(ts); l=synthname(ts); }
				strcpy(tb, l);
				for(i=0;i<Casetab[ct].n;i++){
					int16_t d=(int16_t)w16(tbase+addr);
					uint32_t targ=ts+d;
					/* symbolic only where a label line can actually be
					 * placed -- a garbage entry in a misdecoded table
					 * can point mid-instruction, where the label would
					 * stay undefined and as reports "Relocation error" */
					char *tl = (targ<a1 && label_feasible(targ)) ? labelat(targ,N_TEXT) : 0;
					if(!tl && targ<a1 && label_feasible(targ)){ add_aux(targ); tl=synthname(targ); }
					if(tl){
						strcpy(te, tl);
						if(Asm) fprintf(out, "\t.word %s-%s\n", te, tb);
						else fprintf(out, "\t%08x:  %04x      .word %s-%s\n",
							addr, (unsigned short)d, te, tb);
					} else {
						/* target outside .text (a garbage entry in a
						 * misdecoded/unused table): raw displacement */
						if(Asm) fprintf(out, "\t.word %d\n", d);
						else fprintf(out, "\t%08x:  %04x      .word %d\n",
							addr, (unsigned short)d, d);
					}
					addr+=2;
				}
				continue;
			}
		}
		r = relat(tbase+addr);
		if(r || (Mark && Mark[addr]!=1)){
			/* Data: a relocated location (opcodes are never relocated) or a
			 * byte the control-flow walk didn't reach as an instruction
			 * start. Byte-granular -- VAX instructions aren't word-aligned
			 * like PDP-11's, so a 2-byte data step here could jump straight
			 * over a byte that Mark[] actually marks as a real instruction
			 * start (e.g. a branch target one byte into an "unreached" gap
			 * next to it). */
			if(r){
				int n = r->len==2?4 : r->len==1?2 : 1;
				char sym[256]; uint32_t val = n==4?w32(tbase+addr) : n==2?w16(tbase+addr) : w8(tbase+addr);
				char *dir = n==4?".long" : n==2?".word":".byte";
				if(r->ext && r->symnum<(unsigned)NSym){
					if((int32_t)val) sprintf(sym,"%s+%d",Sym[r->symnum].name,(int32_t)val);
					else strcpy(sym,Sym[r->symnum].name);
				} else {
					char *l = relanchor(val, r);
					if(l) strcpy(sym,l); else sprintf(sym,"%u",val);
				}
				if(Asm) fprintf(out, "\t%s %s\n", dir, sym);
				else { emitaddr(out,addr);
				       fprintf(out, "%s%-8x %s%s %s\n", Objd?"\t":"  ", val, Objd?"\t":"", dir, sym); }
				addr+=n; continue;
			}
			{ int v=w8(tbase+addr);
			  if(Asm) fprintf(out, "\t.byte %d\n", v);
			  else { emitaddr(out,addr);
				 fprintf(out, "%s%02x       %s.byte %d\n", Objd?"\t":"  ", v, Objd?"\t":"", v); }
			  addr+=1; continue; }
		}
		len = decode(tbase+addr, addr, buf);
		if(addr+len > a1){	/* must not straddle the text end */
			int v=w8(tbase+addr);
			if(Asm) fprintf(out, "\t.byte %d\n", v);
			else { emitaddr(out,addr);
				 fprintf(out, "%s%02x       %s.byte %d\n", Objd?"\t":"  ", v, Objd?"\t":"", v); }
			addr+=1; continue;
		}
		if(Asm){
			/* decode() flags OpUnrepro when some operand's encoding
			 * (a D/F_FLOATING short literal, or a register-relative
			 * displacement wider than as's codegen will ever choose on
			 * its own) has no symbolic syntax `as' will faithfully
			 * reproduce -- splice the exact bytes instead of a mnemonic
			 * line that would silently reassemble to something
			 * different (or, for the float case, crash `as' outright).
			 * Listing mode (non-Asm) is unaffected -- still shows the
			 * decoded mnemonic there, since that's for reading, not
			 * reassembling. */
			if(OpUnrepro){
				/* reloc-preserving splice: any relocation-carrying
				 * word inside the instruction must still be emitted as
				 * a symbolic .word/.long (a bare .byte run reproduces
				 * the bytes but silently drops the relocation entry --
				 * a defect a text-content comparison can't even see) */
				i=0;
				while(i<len){
					struct rel *r2 = relat(tbase+addr+i);
					if(r2){
						int n = r2->len==2?4 : r2->len==1?2 : 1;
						char sym[256];
						uint32_t val = n==4?w32(tbase+addr+i) : n==2?w16(tbase+addr+i) : w8(tbase+addr+i);
						char *dir = n==4?".long" : n==2?".word":".byte";
						if(r2->ext && r2->symnum<(unsigned)NSym){
							if((int32_t)val) sprintf(sym,"%s+%d",Sym[r2->symnum].name,(int32_t)val);
							else strcpy(sym,Sym[r2->symnum].name);
						} else {
							char *l = relanchor(val, r2);
							if(l) strcpy(sym,l); else sprintf(sym,"%u",val);
						}
						fprintf(out, "\t%s %s\n", dir, sym);
						i+=n;
					} else {
						fprintf(out, "\t.byte %d\n", w8(tbase+addr+i));
						i++;
					}
				}
			} else
				fprintf(out, "\t%s\n", buf);
			addr+=len; continue;
		}
		emitaddr(out, addr);
		fprintf(out, Objd ? "\t" : " ");
		for(i=0;i<len && i<8;i++) emithex(out, w8(tbase+addr+i));
		emitgap(out, i);
		fprintf(out, "%s\n", buf);
		addr+=len;
	}
	if(a1==Tsize) labels(a1, N_TEXT, out);
}

/* dump the data segment [a0,a0+size) as labelled words; dbase = file offset
 * of address a0. Byte-granular: a data symbol can sit at an odd address. */
/* true if any label -- real (symbol table) or synthetic (.L<addr>, for an
 * unnamed branch/pc-relative target) -- is defined at addr in segment seg */
static int anylabel(uint32_t addr, int seg)
{
	if(haslabel(addr,seg)) return 1;
	return in_aux(addr) && segof(addr)==seg;
}

/* suppress disasm_data's trailing labels(end) call -- set when emitting a
 * CHUNK of the data section whose end is the next chunk's start (the next
 * chunk emits its own labels; printing them twice would define them twice) */
static int NoEndLabels;

static void disasm_data(long dbase, uint32_t a0, uint32_t size, FILE *out)
{
	uint32_t addr=a0, end=a0+size;
	char sym[256], ibuf[512];
	while(addr<end){
		long wo = dbase+(addr-a0);
		struct rel *r;
		labels(addr, N_DATA, out);
		/* code assembled into the data segment (see markdata): emit as
		 * instructions -- a raw .long dump of these reproduces the bytes
		 * but silently drops their pc-relative operand relocations */
		if(DMark && addr>=Daddr && addr-Daddr<Dsize && DMark[addr-Daddr]==1){
			int len = decode(wo, addr, ibuf);
			if(len>=1 && addr+(uint32_t)len<=end){
				if(Asm){
					if(OpUnrepro){
						int k=0;
						while(k<len){
							struct rel *r2 = relat(wo+k);
							if(r2){
								int n = r2->len==2?4 : r2->len==1?2 : 1;
								uint32_t val = n==4?w32(wo+k) : n==2?w16(wo+k) : w8(wo+k);
								char *dir = n==4?".long" : n==2?".word":".byte";
								if(r2->ext && r2->symnum<(unsigned)NSym){
									if((int32_t)val) sprintf(sym,"%s+%d",Sym[r2->symnum].name,(int32_t)val);
									else strcpy(sym,Sym[r2->symnum].name);
								} else {
									char *l = relanchor(val, r2);
									if(l) strcpy(sym,l); else sprintf(sym,"%u",val);
								}
								fprintf(out, "\t%s %s\n", dir, sym);
								k+=n;
							} else {
								fprintf(out, "\t.byte %d\n", w8(wo+k)); k++;
							}
						}
					} else
						fprintf(out, "\t%s\n", ibuf);
				} else {
					int k;
					emitaddr(out, addr);
					fprintf(out, Objd ? "\t" : " ");
					for(k=0;k<len && k<8;k++) emithex(out, w8(wo+k));
					emitgap(out, k);
					fprintf(out, "%s\n", ibuf);
				}
				addr+=len; continue;
			}
		}
		/* Byte-granular: a label -- real or synthetic -- can land at ANY
		 * offset within what would otherwise be a 4-byte .long (e.g. two
		 * different pc-relative references into the same string blob,
		 * landing mid-word into each other's data), not just an odd byte.
		 * A data-resident INSTRUCTION start (DMark, e.g. right after a
		 * clamped case table in srt0.o's boot code) splits the word the
		 * same way -- a .long would swallow the instruction's first bytes.
		 * Fall back to single bytes until clear of the next 4-byte run.
		 * Also fall back when fewer than 4 bytes remain before `end' --
		 * otherwise a full .long would overrun the declared data size. */
#define DCODE(a) (DMark && (a)>=Daddr && (a)-Daddr<Dsize && DMark[(a)-Daddr]==1)
		if(addr+4>end
		   || (addr+1<end && (anylabel(addr+1,N_DATA) || DCODE(addr+1)))
		   || (addr+2<end && (anylabel(addr+2,N_DATA) || DCODE(addr+2)))
		   || (addr+3<end && (anylabel(addr+3,N_DATA) || DCODE(addr+3)))){
			int v=w8(wo);
			fprintf(out, Asm?"\t.byte %d\n":"\t%08x:  %02x        .byte %d\n", Asm?v:addr, v, v);
			addr++; continue;
		}
		r = relat(wo);
		if(r && r->ext && r->symnum<(unsigned)NSym){
			int32_t val=(int32_t)w32(wo);
			if(val) sprintf(sym,"%s+%d",Sym[r->symnum].name,val); else strcpy(sym,Sym[r->symnum].name);
			if(Asm) fprintf(out, "\t.long %s\n", sym);
			else fprintf(out, "\t%08x:  %08x  .long %s\n", addr, w32(wo), sym);
		} else if(r && !r->ext){
			/* A non-extern relocation's symnum is a segment code whose
			 * low bit records whether the ORIGINAL anchor symbol was
			 * external (7=N_DATA|1) or local (6=N_DATA) -- relanchor()
			 * honors that, picking (or synthesizing an invisible) local
			 * anchor when the code says local, so the reassembled reloc
			 * comes out with the same code. (An earlier version used
			 * orsynth() here unconditionally, which resolved the address
			 * fine but silently flipped 6 into 7 whenever a global
			 * symbol shadowed the original's stripped local label.) */
			uint32_t val=w32(wo); char *l = relanchor(val, r);
			if(l){ if(Asm) fprintf(out,"\t.long %s\n",l); else fprintf(out,"\t%08x:  %08x  .long %s\n",addr,val,l); }
			else { if(Asm) fprintf(out,"\t.long %u\n",val); else fprintf(out,"\t%08x:  %08x  .long %u\n",addr,val,val); }
		} else {
			uint32_t val=w32(wo);
			if(Asm) fprintf(out, "\t.long %u\n", val);
			else fprintf(out, "\t%08x:  %08x  .long %u\n", addr, val, val);
		}
		addr+=4;
	}
	if(!NoEndLabels) labels(end, N_DATA, out);
}

/* bss has no file content -- and this assembler has no `.bss' directive or
 * `.'/location-counter assignment AT ALL (checked directly in asparse.c:
 * only .comm/.lcomm exist). `.bss' + `.=.+N', tried first, is simply not
 * valid syntax here -- unnoticed until this was exercised for the first
 * time on a real non-kernel object, since none of the ~71-file kernel
 * corpus happens to have non-empty per-object bss (C-compiled kernel
 * globals all go through .comm instead). `.lcomm name,size' is the actual
 * mechanism: verified it allocates SEQUENTIALLY within the object's own
 * bss segment (two back-to-back .lcomm's pack with no gap), giving each
 * a real, predictable address -- exactly what's needed here. A gap with
 * no real symbol (and nothing else referencing it) doesn't need its own
 * declaration at all; it's simply folded into the following reservation's
 * size. Multiple names aliased to the same address get `.set` to each
 * other, same as the text/data label-emission convention elsewhere. */
static void dump_bss(uint32_t a0, uint32_t size, FILE *out)
{
	uint32_t addr=a0, end=a0+size;
	char **emit=0; int nemit=0, cap=0, j;	/* names already emitted this pass */
	while(addr<end){
		uint32_t next=addr+1; int i; char *primary=0;
		for(i=0;i<NSym;i++)
			if(Sym[i].value==addr && BASETYPE(Sym[i].type)==N_BSS
			   && Sym[i].name[0] && is_ident(Sym[i].name)){
				/* a linked executable's symtab carries the same static
				 * (_destcol, _sccsid) from several objects, at different bss
				 * addresses; emitting a second .lcomm/.set for that name is a
				 * redefinition. Emit each name once; a duplicate's space is
				 * still reserved below under a synthetic name. */
				int dup=0;
				for(j=0;j<nemit;j++) if(!strcmp(emit[j],Sym[i].name)){ dup=1; break; }
				if(dup) continue;
				if(!primary) primary=Sym[i].name;
				else fprintf(out, ".set\t%s,%s\n", Sym[i].name, primary);
				if(nemit>=cap){ cap=cap?cap*2:32; emit=realloc(emit,cap*sizeof(char*)); }
				emit[nemit++]=Sym[i].name;
			}
		if(!primary && in_aux(addr) && segof(addr)==N_BSS) primary=synthname(addr);
		while(next<end && !haslabel(next,N_BSS)
		      && !(in_aux(next) && segof(next)==N_BSS)) next++;
		if(!primary) primary=synthname(addr);
		fprintf(out, ".lcomm\t%s,%u\n", primary, next-addr);
		addr=next;
	}
	free(emit);
}

/* next bss address > x that carries a real symbol or a synthetic (aux)
 * label, or `bend' -- the boundary a .lcomm reservation must stop at */
static uint32_t nextbssbound(uint32_t x, uint32_t bend)
{
	uint32_t best=bend; int i;
	for(i=0;i<NSym;i++)
		if(BASETYPE(Sym[i].type)==N_BSS && Sym[i].name[0]
		   && Sym[i].value>x && Sym[i].value<best)
			best=Sym[i].value;
	for(i=0;i<NAuxSet;i++)
		if(segof(AuxSet[i])==N_BSS && AuxSet[i]>x && AuxSet[i]<best)
			best=AuxSet[i];
	return best;
}
/* emit .lcomm reservations advancing *bcur up to `upto': synthetic-labeled
 * runs where an aux label marks the address, anonymous LL fillers for a
 * leading gap with nothing at its start (rare; costs one visible 'b'
 * symbol, unavoidable -- .lcomm needs a name and its tag isn't LABELID) */
static void bssfill(uint32_t *bcur, uint32_t upto, uint32_t bend, FILE *out)
{
	while(*bcur < upto){
		uint32_t nb = nextbssbound(*bcur, bend);
		if(nb > upto) nb = upto;
		fprintf(out, ".lcomm\t%s,%u\n", synthname(*bcur), nb - *bcur);
		*bcur = nb;
	}
}

static void banner(FILE *out, char *what, int magic, uint32_t text, uint32_t data, uint32_t bss)
{
	int c = Asm ? '#' : ';';
	fprintf(out, "%c %s  --  vax-bsd41-das%s\n", c, what, Asm?" -a (reassemblable)":" disassembly");
	if(!Asm)
		fprintf(out, "; magic 0%o  text %u  data %u  bss %u  (%d symbols)\n",
			magic, text, data, bss, NSym);
	fprintf(out, "\n");
}

/* Disassemble one self-contained object (exec header at file offset `base') --
 * a bare .o or an archive member -- to `out'. */
/* After emitting the interleaved -a output to `buf' (NUL-terminated), would
 * as allocate the real bss symbols at their recorded addresses?  as assigns
 * bss addresses in first-SEEN (DECLITERATE) order, so the first whole-token
 * occurrence of each bss name -- in a .lcomm OR an operand, whichever das
 * wrote first -- must ascend by address.  If a higher-addressed symbol is
 * seen before a lower one, as misplaces them and every referencing operand
 * is off (libc_p ruserpass.o: _preS seen before _f but addressed after).
 * Lets do_object detect when the symtab-order interleave fails to reproduce
 * the bss layout and fall back to the address-order preamble. */
static int bss_order_ok(const char *buf)
{
	int i, k, ok=1;
	long *fo = malloc((NSym?NSym:1)*sizeof(long));
	for(i=0;i<NSym;i++){
		fo[i]=-1;
		if(BASETYPE(Sym[i].type)!=N_BSS || !Sym[i].name[0] || !is_ident(Sym[i].name)) continue;
		{ const char *p=buf; size_t n=strlen(Sym[i].name);
		  while((p=strstr(p, Sym[i].name))!=0){
			char bc=(p==buf)?0:p[-1], ac=p[n];
			int wb=!((bc>='A'&&bc<='Z')||(bc>='a'&&bc<='z')||(bc>='0'&&bc<='9')||bc=='_'||bc=='.'||bc=='$');
			int wa=!((ac>='A'&&ac<='Z')||(ac>='a'&&ac<='z')||(ac>='0'&&ac<='9')||ac=='_'||ac=='.'||ac=='$');
			if(wb&&wa){ fo[i]=(long)(p-buf); break; }
			p++;
		  }
		}
	}
	for(i=0;i<NSym && ok;i++){
		if(fo[i]<0) continue;
		for(k=0;k<NSym;k++){
			if(fo[k]<0) continue;
			if(fo[i]<fo[k] && Sym[i].value>Sym[k].value){ ok=0; break; }
		}
	}
	free(fo);
	return ok;
}

static int symcmp(const void *a, const void *b)
{ return strcmp(Sym[*(const int*)a].name, Sym[*(const int*)b].name); }

static void do_object(long base, long objend, char *what, FILE *out, int linked)
{
	uint32_t magic=w32(base), origin=0, text, data=w32(base+8), bss=w32(base+12),
		 syms=w32(base+16), trsize=w32(base+24), drsize=w32(base+28);
	long TBASE, DBASE, RT, RD, SYMOFF, STROFF;
	uint32_t bias, entry;
	int i;

	/* NetBSD/OpenBSD MID-tagged: the 32-byte header maps as the head of the
	 * text segment (TBASE=base, a_text counts it) and the image loads at
	 * 0x1000.  Treat that load address like the system-space bias below --
	 * subtract it to reach das's 0-based per-segment model -- so entry lands
	 * past the header and every text/data/bss symbol normalizes with it. */
	if(midmag(base, &magic)) origin = MIDTAG_TXTADDR;
	text = w32(base+4);
	TBASE = base + (origin ? 0 : (magic==ZMAGIC ? 1024 : 32));
	DBASE = TBASE+text;
	RT = DBASE+data; RD = RT+trsize; SYMOFF = RD+drsize; STROFF = SYMOFF+syms;
	bias = origin ? origin : (w32(base+20) & 0x80000000u);
	entry = w32(base+20) - bias;

	Tbase=TBASE; Tsize=text; Dbase=DBASE; Dsize=data; Bsz=bss; Daddr=text; Baddr=text+data; NAuxSet=0;
	HasReloc = trsize||drsize;
	readrel(RT, trsize/8, &Trel, &NTrel);
	readrel(RD, drsize/8, &Drel, &NDrel);
	readsyms(SYMOFF, syms, STROFF, objend);
	/* A kernel is linked in VAX system space (0x80000000+), and a MID-tagged
	 * image at 0x1000; normalize either one's segment-relative symbol values
	 * and entry to das's 0-based per-segment model so markcode/labels work
	 * unchanged.  No-op for a plain user image (bias 0). */
	if(bias) for(i=0;i<NSym;i++){ int bt=BASETYPE(Sym[i].type);
		if(bt==N_TEXT||bt==N_DATA||bt==N_BSS) Sym[i].value -= bias; }

	/* Flag names defined at >1 distinct address (unusable as labels -- see
	 * labelat).  O(N log N) via a name-sorted index.  Objects have none; only
	 * linked executables repeat per-object filename/static locals. */
	for(i=0;i<NSym;i++) Sym[i].dup=0;
	if(Asm && NSym>1){
		int *ord=malloc(NSym*sizeof(int)), a, b;
		for(i=0;i<NSym;i++) ord[i]=i;
		qsort(ord, NSym, sizeof(int), symcmp);
		for(a=0;a<NSym;a=b){
			for(b=a+1; b<NSym && !strcmp(Sym[ord[b]].name,Sym[ord[a]].name); b++) ;
			if(b-a>1){ int k, diff=0; uint32_t v0=Sym[ord[a]].value;
				for(k=a;k<b;k++) if(Sym[ord[k]].value!=v0){ diff=1; break; }
				if(diff) for(k=a;k<b;k++) Sym[ord[k]].dup=1; }
		}
		free(ord);
	}

	Mark = text>0 ? calloc(text,1) : 0;
	Targ = text>0 ? calloc(text,1) : 0;
	markcode(TBASE, text, entry, !HasReloc);
	DMark = data>0 ? calloc(data,1) : 0;
	markdata();
	LabelDone = NSym>0 ? calloc(NSym,1) : 0;
	if(AuxDone) memset(AuxDone,0,NAuxCap);

	banner(out, what, magic, text, data, bss);
	if(Asm && bias==0 && !linked){
		/* The symbol-table-order interleave below is for RELOCATABLE objects
		 * (full-file .o reproduction) and a near-no-op for a stripped linked
		 * image (NSym==0, no symbols to interleave).  A system-space KERNEL
		 * (bias!=0) must NOT use it: it needs no .o symbol order (the bar is
		 * text+data content), and its data chunking re-emits synthetic labels
		 * ("Redefinition of LL..").  The kernel falls to the simple
		 * straight-through emission below, where LabelDone makes each label
		 * appear exactly once.  (bias, not HasReloc, is the discriminator:
		 * a reloc-free .o -- lib300's plotting routines -- must stay on the
		 * interleave, and it has a_entry 0 like every object.)
		 *
		 * Reassemblable output must reproduce the SYMBOL TABLE ORDER of
		 * the original, because as writes symbols in slot-ALLOCATION
		 * order -- the order each name is FIRST SEEN anywhere in the
		 * input, whether by declaration directive, label definition, or
		 * plain operand reference (freezesymtab/symwrite walk
		 * DECLITERATE, assyms.c) -- and external relocations store
		 * symbol table INDICES, so a permuted table rewrites reloc
		 * bytes too. The original .o's own symbol table order is a
		 * faithful RECORD of the original .s stream's first-seen order.
		 *
		 * Strategy: generate the body (text+data) into memory, find
		 * each symbol's first textual mention in it, then write the
		 * final output by walking the ORIGINAL symtab order --
		 * streaming body chunks up to each label/local's first mention
		 * and inserting the declaration directives (.comm/.globl/.set/
		 * .lcomm) between chunks at exactly their original positions.
		 * Stream mentions replicate the original's (same instructions,
		 * same label addresses), and each directive is inserted at the
		 * earliest position consistent with the original order, so the
		 * resulting slot order equals the original symtab order.
		 * (Earlier versions grouped all declarations in a preamble --
		 * right for plain C-compiled objects, whose compiler emits all
		 * its declarations up front, but wrong for hand-written .s with
		 * data defined before text (libm's sin.s), or asm() labels
		 * preceding late declarations (trap.c's "ok:").)
		 *
		 * Section order: .data is emitted before .text when the
		 * original's first data-segment symbol precedes its first
		 * text-segment symbol in the symtab -- i.e. when the original
		 * .s itself was written data-first -- since label-definition
		 * lines are mentions too and their order must match.
		 *
		 * Per-kind directives:
		 *   common      = ISEXT && N_UNDF && value!=0: .comm name,size
		 *   plain ext   = .globl (unconditional -- also pins the slot
		 *                 position for a declared-but-unreferenced
		 *                 undefined external, which nothing else would
		 *                 recreate)
		 *   ext ABS     = .globl + .set
		 *   local ABS   = .set name,value
		 *   bss         = .lcomm name,size -- size runs to the next
		 *                 real-or-synthetic bss boundary so unreferenced
		 *                 gaps fold into the preceding reservation;
		 *                 same-address groups get size 0 for all but the
		 *                 last. (freezesymtab assigns bss addresses by
		 *                 slot order, so real bss symbols are guaranteed
		 *                 ascending-address in original symtab order.)
		 *   local text/data labels: no directive -- their label lines
		 *                 and operand references in the body ARE their
		 *                 mentions; the walk just advances the stream
		 *                 cursor past each one's first mention. */
		char *body=0; size_t bodylen=0;
		long *first;
		FILE *bf;
		int dataok=1, firstdata=-1;
		/* data-section chunking sanity: real data symbols must ascend by
		 * address in symtab order (true for all compiler output -- data
		 * label slot order and address order are both the .s emission
		 * order), or per-symbol chunk insertion would scramble the bytes */
		{ uint32_t pv=0; int have=0;
		  for(i=0;i<NSym;i++){
			if(BASETYPE(Sym[i].type)!=N_DATA || !Sym[i].name[0]) continue;
			if(firstdata<0) firstdata=i;
			if(have && Sym[i].value<pv){ dataok=0; break; }
			pv=Sym[i].value; have=1; } }
		char *dmention;
		/* pass 1: discover synthetic labels (AuxSet) so pass 2 is stable */
		NAuxSet=0;
		if(LabelDone) memset(LabelDone,0,NSym);
		if(AuxDone) memset(AuxDone,0,NAuxCap);
		bf=fopen("/dev/null","w");
		if(bf){ disasm_text(TBASE,0,text,bf); if(data) disasm_data(DBASE,text,data,bf); fclose(bf); }
		/* pass 2: the real body -- TEXT ONLY; the data section is emitted
		 * later as per-symbol chunks inserted at each data symbol's
		 * original symtab position (the compiler toggles .data/.text per
		 * source declaration, so data-symbol slots interleave arbitrarily
		 * with text symbols -- machdep.o's "bad" label sits between two
		 * runs of data globals; neither a data-first nor a text-first
		 * monolithic section order can reproduce that) */
		if(LabelDone) memset(LabelDone,0,NSym);
		if(AuxDone) memset(AuxDone,0,NAuxCap);
		bf=open_memstream(&body,&bodylen);
		fprintf(bf,".text\n"); disasm_text(TBASE,0,text,bf);
		fclose(bf);
		/* first mention (as end-of-that-line offset) of each symbol name */
		first = malloc(NSym*sizeof(long));
		dmention = calloc(NSym?NSym:1,1);
		{
			size_t p=0; int *nlen=malloc(NSym*sizeof(int));
			for(i=0;i<NSym;i++){ first[i]=-1; nlen[i]=strlen(Sym[i].name); }
			while(p<bodylen){
				char c=body[p];
				if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='_'||c=='.'){
					size_t s=p, n;
					while(p<bodylen){
						c=body[p];
						if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='.') p++;
						else break;
					}
					n=p-s;
					for(i=0;i<NSym;i++)
						if(first[i]<0 && (size_t)nlen[i]==n && !strncmp(Sym[i].name,body+s,n)){
							char *nl=memchr(body+p,'\n',bodylen-p);
							first[i] = nl ? (nl-body)+1 : (long)bodylen;
						}
				} else p++;
			}
			/* scan the DATA section's content for symbol REFERENCES
			 * (label-definition lines excluded: a token at line start
			 * followed by ':') -- a local data symbol referenced from
			 * data content is pinned by that reference in the tail, but
			 * one with NO reference anywhere can only be pinned by its
			 * own label line, which then must be emitted at its symtab
			 * position (locore's eSysmap) */
			if(data){
				char *dbody=0; size_t dlen=0;
				FILE *df;
				if(LabelDone) memset(LabelDone,0,NSym);
				if(AuxDone) memset(AuxDone,0,NAuxCap);
				df=open_memstream(&dbody,&dlen);
				disasm_data(DBASE, text, data, df);
				fclose(df);
				p=0;
				while(p<dlen){
					char c=dbody[p];
					if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='_'||c=='.'){
						size_t s=p, n;
						int atbol = (s==0 || dbody[s-1]=='\n');
						while(p<dlen){
							c=dbody[p];
							if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='.') p++;
							else break;
						}
						n=p-s;
						if(atbol && p<dlen && dbody[p]==':') continue; /* definition */
						for(i=0;i<NSym;i++)
							if(!dmention[i] && (size_t)nlen[i]==n && !strncmp(Sym[i].name,dbody+s,n))
								dmention[i]=1;
					} else p++;
				}
				free(dbody);
			}
			free(nlen);
		}
		/* interleaved output, with a bss-allocation retry.  Emit to a buffer;
		 * if as would NOT place the bss symbols at their recorded addresses
		 * under the symtab-order interleave (a higher-addressed symbol seen
		 * before a lower one -- libc_p ruserpass.o), re-emit with all bss .lcomm
		 * hoisted to the preamble in ascending-address order (dump_bss), pinning
		 * the allocation order before any reference.  SAFE BY CONSTRUCTION: a
		 * currently-correct object allocates in ascending order, passes the
		 * check, and is emitted UNCHANGED byte-for-byte -- so no full-file match
		 * can regress; only a genuinely-misallocated object takes the fallback,
		 * trading its symtab order (metadata residue) for byte-exact text+data. */
		{
		    FILE *realout=out; char *obuf=0; size_t olen=0; int attempt;
		    for(attempt=0; attempt<2; attempt++){
			int bss_preamble=(attempt==1);
			if(obuf){ free(obuf); obuf=0; }
			if(LabelDone) memset(LabelDone,0,NSym);
			if(AuxDone) memset(AuxDone,0,NAuxCap);
			out=open_memstream(&obuf,&olen);
			{

			size_t cur=0;
			uint32_t bcur=text+data, bend=text+data+bss;
			int lastbss=-1;
			for(i=0;i<NSym;i++)
				if(BASETYPE(Sym[i].type)==N_BSS && Sym[i].name[0]) lastbss=i;
			if(bss_preamble){ dump_bss(text+data, bss, out); bcur=bend; }
			else if(bss && lastbss<0)
				/* only synthetic (aux) bss extents exist: their .lcomm
				 * lines MUST precede every operand mention, or the
				 * mentions create the slots in first-use order and
				 * freezesymtab hands out ascending addresses in THAT
				 * order -- wrong whenever first-use order isn't
				 * ascending-address order (libI77uc_fmtlib mentions its
				 * 480 cell before its 448 one). With no real bss symbol
				 * there's no symtab-order constraint to honor anyway --
				 * the LL names are extra symbols regardless. */
				bssfill(&bcur, bend, bend, out);
			uint32_t tailstart=text;	/* data content not emitted early */
			int firsttext=-1, earlyactive=0;
			for(i=0;i<NSym;i++)
				if(BASETYPE(Sym[i].type)==N_TEXT && Sym[i].name[0]){ firsttext=i; break; }
			for(i=0;i<NSym;i++){
				int t=BASETYPE(Sym[i].type);
				if(!Sym[i].name[0]) continue;
				/* a name as's scanner can't tokenize (ld args, Lisp hyphens)
				 * can be neither a label nor a .globl/.comm/.set/.lcomm --
				 * skip it entirely; it is never referenced (numeric operands). */
				if(!is_ident(Sym[i].name)) continue;
				/* a linked executable's symtab legally carries the SAME name
				 * several times (each input object's own statics -- _destcol,
				 * _sccsid). Only the first occurrence may emit a directive/
				 * label; a later duplicate would be a redefinition ("Redefinition
				 * of _destcol", the games/vaxingres ASFAILs). A relocatable
				 * object never has duplicate names, so this is a no-op there. */
				if(!HasReloc){
					int j, dup=0;
					for(j=0;j<i;j++)
						if(Sym[j].name[0] && !strcmp(Sym[j].name,Sym[i].name)){ dup=1; break; }
					if(dup) continue;
				}
				if(t==N_DATA && data
				   && ( (dataok && !ISEXT(Sym[i].type)
				         && (firsttext<0 || i<firsttext))	/* data-first hand asm */
				     || (!ISEXT(Sym[i].type) && first[i]<0
				         && !dmention[i])			/* label-pinned local */
				     || earlyactive )){				/* stream already forced early */
					/* an "early" local data symbol -- it precedes every
					 * text symbol in the original symtab, so the original
					 * .s was written data-first there (libm's sin.s,
					 * libtermlib's tputs.s) and only this symbol's LABEL
					 * LINE can pin its slot that early. Emit its chunk
					 * (label + content, through the next real data
					 * symbol's address) right here; such leading data is
					 * constants and carries no symbol mentions. All
					 * other data content stays in the monolithic tail:
					 * an EXT data symbol's slot is pinned by .globl at
					 * its walk position (below), and a later local one
					 * by its text-operand mention or its label line in
					 * the tail -- both already in stream order (conf.c's
					 * _devsw initializer at the END of the file whose
					 * slot comes from the code's own first reference;
					 * machdep.c's data globals declared between
					 * functions, pinned by .globl). */
					int j, latersame=0;
					uint32_t v=Sym[i].value, e=text+data;
					if(ISEXT(Sym[i].type))
						fprintf(out, ".globl\t%s\n", Sym[i].name);
					if(v<tailstart || v>text+data){
						/* content (and this label) already went out
						 * inside an earlier chunk */
						earlyactive=1;
						continue;
					}
					/* a later-walk same-address symbol owns the content
					 * (locore's eSysmap/_cpu pair: eSysmap's label must
					 * come out first, then the _Syssize .set directive,
					 * then _cpu's label AND the content -- all at one
					 * address) */
					for(j=i+1;j<NSym;j++)
						if(BASETYPE(Sym[j].type)==N_DATA && Sym[j].name[0]
						   && Sym[j].value==v){ latersame=1; break; }
					for(j=0;j<NSym;j++)
						if(BASETYPE(Sym[j].type)==N_DATA && Sym[j].name[0]
						   && Sym[j].value>v && Sym[j].value<e) e=Sym[j].value;
					fprintf(out, ".data\n");
					LabelSuppressAddr=v; LabelSuppressIdx=i;
					if(v>tailstart){	/* not-yet-emitted lower content rides in front */
						NoEndLabels=1;
						disasm_data(DBASE+(tailstart-text), tailstart, v-tailstart, out);
						NoEndLabels=0;
					}
					if(latersame){
						labels(v, N_DATA, out);	/* label(s) <= i only */
						tailstart = v;
					} else {
						NoEndLabels=1;
						disasm_data(DBASE+(v-text), v, e-v, out);
						NoEndLabels=0;
						tailstart = e;
					}
					LabelSuppressAddr=0xffffffff;
					fprintf(out, ".text\n");
					earlyactive=1;
					continue;
				}
				if(!ISEXT(Sym[i].type) && (t==N_TEXT||t==N_DATA)){
					/* pure stream symbol: advance past its first mention */
					if(first[i]>=0 && (size_t)first[i]>cur){
						fwrite(body+cur,1,first[i]-cur,out); cur=first[i];
					}
					continue;
				}
				/* every directive kind (comm/globl/set/lcomm) inserts at
				 * the CURRENT cursor -- the earliest position consistent
				 * with the original symtab order -- never delayed to the
				 * symbol's own later mention: a declared-before-use
				 * symbol (C bss variables: declared in source order,
				 * first USED in a different order) must get its slot
				 * from the directive, not from the use. (An earlier
				 * draft advanced to the bss symbol's mention first,
				 * which regressed exactly the declaration-order files
				 * the preamble fix had solved.) */
				if(ISEXT(Sym[i].type) && t==N_UNDF && Sym[i].value!=0)
					fprintf(out, ".comm\t%s,%u\n", Sym[i].name, Sym[i].value);
				else if(t==N_BSS){
					uint32_t v=Sym[i].value, sz; int j, shared=0;
					if(bss_preamble){
						if(ISEXT(Sym[i].type)) fprintf(out, ".globl\t%s\n", Sym[i].name);
						continue;
					}
					if(v>bend) v=bend;
					bssfill(&bcur, v, bend, out);
					if(ISEXT(Sym[i].type))
						fprintf(out, ".globl\t%s\n", Sym[i].name);
					for(j=i+1;j<NSym;j++)
						if(BASETYPE(Sym[j].type)==N_BSS && Sym[j].name[0]
						   && Sym[j].value==Sym[i].value){ shared=1; break; }
					sz = shared ? 0 : nextbssbound(Sym[i].value, bend)-Sym[i].value;
					fprintf(out, ".lcomm\t%s,%u\n", Sym[i].name, sz);
					bcur = Sym[i].value + sz;
					if(i==lastbss && bss) bssfill(&bcur, bend, bend, out);
				}
				else if(ISEXT(Sym[i].type)){
					fprintf(out, ".globl\t%s\n", Sym[i].name);
					if(t==N_ABS)
						fprintf(out, ".set\t%s,%u\n", Sym[i].name, Sym[i].value);
				}
				else if(t==N_ABS)
					fprintf(out, ".set\t%s,%u\n", Sym[i].name, Sym[i].value);
			}
			if(cur<bodylen) fwrite(body+cur,1,bodylen-cur,out);
			if(data && tailstart<text+data){
				/* everything not emitted as an early chunk: the
				 * monolithic data tail, labels included */
				fprintf(out, "\n.data\n");
				disasm_data(DBASE+(tailstart-text), tailstart, text+data-tailstart, out);
			}
		}
			fclose(out); out=realout;
			if(attempt==0 && bss && !bss_order_ok(obuf)) continue;
			break;
		    }
		    fwrite(obuf,1,olen,realout); free(obuf);
		}
		
		free(first); free(body); free(dmention);
	} else {
		if(Asm){
			/* discovery pass: a single straight emission would leave a
			 * BACKWARD-referenced synthetic label undefined (its definition
			 * point is passed before a later instruction references it, e.g.
			 * a casel table's "-LLtabstart"). Disassemble once to /dev/null
			 * to populate the aux-label set, then reset the once-only
			 * trackers and emit for real. */
			FILE *bf=fopen("/dev/null","w");
			NAuxSet=0;
			if(LabelDone) memset(LabelDone,0,NSym);
			if(AuxDone) memset(AuxDone,0,NAuxCap);
			if(bf){ disasm_text(TBASE,0,text,bf); if(data) disasm_data(DBASE,text,data,bf); fclose(bf); }
			if(LabelDone) memset(LabelDone,0,NSym);
			if(AuxDone) memset(AuxDone,0,NAuxCap);
		}
		fprintf(out, ".text\n");
		disasm_text(TBASE, 0, text, out);
		if(data){ fprintf(out, "\n.data\n"); disasm_data(DBASE, text, data, out); }
		if(bss){
			/* ".bss" is not a real pseudo-op in this assembler (no
			 * PSEUDO(".bss",...) entry) -- the header is a listing-mode
			 * convenience only; in -a mode (a symbol-bearing linked image
			 * routed here) dump_bss's own .lcomm/.set lines are the content. */
			if(!Asm) fprintf(out, "\n.bss\n");
			dump_bss(text+data, bss, out);
		}
	}
	free(Mark); Mark=0; free(Targ); Targ=0;
	free(DMark); DMark=0; free(LabelDone); LabelDone=0;
	free(Trel); Trel=0; free(Drel); Drel=0;
}

static FILE *openpart(char *stem, char *obj, int seq)
{
	static char path[1200]; char clean[64]; int i;
	for(i=0;obj[i] && i<60;i++) clean[i] = (obj[i]=='/')?'_':obj[i];
	clean[i]=0;
	if(seq) snprintf(path, sizeof path, "%s.%s.%d.dis", stem, clean, seq);
	else snprintf(path, sizeof path, "%s.%s.dis", stem, clean);
	{ FILE *f=fopen(path,"w");
	  if(!f){ perror(path); exit(1); }
	  fprintf(stderr, "%s\n", path);
	  return f; }
}

/* A linked a.out: split text into per-object listings via the N_FN file
 * symbols `ld' left behind; emit the (unsplittable) data/bss once. */
static void do_aout_split(char *stem, int tostdout)
{
	/* A MID-tagged image is always a linked executable (no relocatable-object
	 * split to do), and its header layout differs -- hand it straight to
	 * do_object, which decodes the midmag and normalizes the 0x1000 base. */
	if(midmag(0, 0)){ do_object(0, FLEN, stem, stdout, tostdout); return; }

	uint32_t text=w32(4), data=w32(8), bss=w32(12), syms=w32(16),
		 trsize=w32(24), drsize=w32(28);
	long TBASE = (w32(0)==ZMAGIC?1024:32), DBASE=TBASE+text;
	long RT=DBASE+data, RD=RT+trsize, SYMOFF=RD+drsize, STROFF=SYMOFF+syms;
	int i, k, fn[2048], nfn=0;

	Tbase=TBASE; Tsize=text; Dbase=DBASE; Dsize=data; Bsz=bss; Daddr=text; Baddr=text+data; NAuxSet=0;
	HasReloc = trsize||drsize;
	readrel(RT, trsize/8, &Trel, &NTrel);
	readrel(RD, drsize/8, &Drel, &NDrel);
	readsyms(SYMOFF, syms, STROFF, FLEN);
	for(i=0;i<NSym;i++) if(BASETYPE(Sym[i].type)==N_FN && nfn<2048) fn[nfn++]=i;
	for(i=1;i<nfn;i++){ int t=fn[i],j=i;
		while(j>0 && Sym[fn[j-1]].value>Sym[t].value){ fn[j]=fn[j-1]; j--; }
		fn[j]=t; }

	if(nfn==0 || tostdout){ do_object(0, FLEN, stem, stdout, tostdout); return; }

	{ uint32_t bias = w32(20) & 0x80000000u; int j;	/* system-space kernel: normalize */
	  if(bias) for(j=0;j<NSym;j++){ int bt=BASETYPE(Sym[j].type);
		if(bt==N_TEXT||bt==N_DATA||bt==N_BSS) Sym[j].value -= bias; } }
	Mark = text>0 ? calloc(text,1) : 0;
	Targ = text>0 ? calloc(text,1) : 0;
	markcode(TBASE, text, (w32(20)&0x7fffffffu), !HasReloc);
	for(k=0;k<nfn;k++){
		uint32_t a0=Sym[fn[k]].value;
		uint32_t a1=(k+1<nfn)?Sym[fn[k+1]].value:text;
		int dup=0, j;
		for(j=0;j<k;j++) if(!strcmp(Sym[fn[j]].name,Sym[fn[k]].name)) dup++;
		{ FILE *out=openpart(stem, Sym[fn[k]].name, dup);
		  banner(out, Sym[fn[k]].name, w32(0), a1-a0, 0, 0);
		  fprintf(out, ".text\n");
		  disasm_text(TBASE, a0, a1, out);
		  fclose(out); }
	}
	free(Mark); Mark=0; free(Targ); Targ=0;
	if(data || bss){
		FILE *out=openpart(stem, "DATA", 0);
		banner(out, "shared data/bss (object split not determinable)", w32(0), 0, data, bss);
		if(data){ fprintf(out, ".data\n"); disasm_data(DBASE, text, data, out); }
		if(bss){
		/* unlike .text/.data, ".bss" is not a real pseudo-op in this
		 * assembler (no PSEUDO(".bss",...) entry at all) -- only a
		 * human-readable header in listing mode, omitted in -a mode
		 * since dump_bss's own .lcomm lines are the real content. */
		fprintf(out, Asm ? "\n" : "\n.bss\n");
		dump_bss(text+data, bss, out);
	}
		fclose(out);
	}
}

/* Is this a pre-4.0 (32V/3BSD) archive? -- 4-byte int magic 0177545. */
static int old_archive(void)
{
	return FLEN>=4 && (F[0]&0xff)==0x65 && (F[1]&0xff)==0xff && F[2]==0 && F[3]==0;
}

/* An archive: disassemble each object member to its own listing.  Handles
 * both the 4.0+ portable "!<arch>\n" format (60-byte ascii ar_hdr, size as
 * decimal text @ +48) and the pre-4.0 32V/3BSD format (4-byte int magic
 * 0177545, then 32-byte BINARY ar_hdr: name[14], size as an LE long @ +28).
 * Members are even-rounded in both. */
static void do_archive(char *stem, int tostdout)
{
	int old = old_archive();
	int hsz = old ? 32 : 60;
	long off = old ? 4 : SARMAG;
	while(off+hsz <= FLEN){
		char name[17]; int i; long size, mbase;
		if(old){
			for(i=0;i<14;i++) name[i]=F[off+i];
			name[14]=0;
			for(i=13;i>=0 && (name[i]==' '||name[i]==0);i--) name[i]=0;
			size = w32(off+28);		/* ar_size @ struct offset 28 */
		} else {
			for(i=0;i<16;i++) name[i]=F[off+i];
			name[16]=0;
			for(i=15;i>=0 && (name[i]==' '||name[i]==0||name[i]=='/');i--) name[i]=0;
			size = 0;
			for(i=0;i<10;i++){ int c=F[off+48+i]; if(c<'0'||c>'9') break; size=size*10+(c-'0'); }
		}
		mbase = off+hsz;
		if(name[0] && strcmp(name,"__.SYMDEF")){
			uint32_t magic=w32(mbase);
			if(magic==OMAGIC || magic==NMAGIC || magic==ZMAGIC){
				FILE *out = tostdout ? stdout : openpart(stem, name, 0);
				do_object(mbase, mbase+size, name, out, 0);
				if(!tostdout) fclose(out);
			}
		}
		off = mbase + size + (size&1);
	}
}

/* ---- ELF32-VAX front end ----------------------------------------------------
 * das reads VAX a.out natively; this decodes the ELF32-VAX that `vax11-as -melf'
 * and the ELF universes (NetBSD/OpenBSD) emit.  The decoder is unchanged -- it
 * is fed the SAME segment/symbol globals the a.out path fills, so every operand
 * form and addressing mode already works.  A relocatable object (as -melf) puts
 * .text/.data/.bss at addr 0 with section-relative symbols and RELA relocations;
 * a linked image gives its sections real addresses.  Either way each symbol is
 * normalised into das's contiguous [text | data | bss] address model: subtract
 * the symbol's own section sh_addr, then add the preceding segments' sizes.
 * Reloc indices reference the symbol table in file order, so every ELF symbol is
 * kept (section symbols carry an empty name and so label nothing). */
#define ELF_SHT_PROGBITS 1
#define ELF_SHT_SYMTAB	 2
#define ELF_SHT_RELA	 4
#define ELF_SHT_NOBITS	 8
#define ELF_SHF_WRITE	 1
#define ELF_SHF_EXECINSTR 4
#define ELF_STT_SECTION	 3

static int is_elf(void)
{
	return FLEN>=52 && (F[0]&0xff)==0x7f && F[1]=='E' && F[2]=='L' && F[3]=='F'
	       && F[4]==1 /*ELFCLASS32*/ && F[5]==1 /*ELFDATA2LSB, what a VAX writes*/;
}

static void elf_object(char *stem)
{
	long shoff=w32(32); int shentsize=w16(46), shnum=w16(48);
	uint32_t entry_va=w32(24);
	long txsh=-1,dtsh=-1,bssh=-1;
	long text_off=0,text_sz=0,text_addr=0, data_off=0,data_sz=0,data_addr=0,
	     bss_sz=0,bss_addr=0, symoff=0,symsz=0,stroff=0;
	int *symseg=0, nsym=0, i;
	FILE *out=stdout;

	/* the sections das needs: first executable PROGBITS is .text, first
	 * writable PROGBITS is .data, first NOBITS is .bss, the SYMTAB and the
	 * STRTAB it links to. */
	for(i=0;i<shnum;i++){
		long sh=shoff+(long)i*shentsize;
		uint32_t ty,fl,addr,off,sz;
		if(sh+40>FLEN) break;
		ty=w32(sh+4); fl=w32(sh+8); addr=w32(sh+12); off=w32(sh+16); sz=w32(sh+20);
		if(ty==ELF_SHT_PROGBITS && (fl&ELF_SHF_EXECINSTR) && txsh<0){
			txsh=i; text_off=off; text_sz=sz; text_addr=addr;
		} else if(ty==ELF_SHT_PROGBITS && (fl&ELF_SHF_WRITE) && dtsh<0){
			dtsh=i; data_off=off; data_sz=sz; data_addr=addr;
		} else if(ty==ELF_SHT_NOBITS && bssh<0){
			bssh=i; bss_sz=sz; bss_addr=addr;
		} else if(ty==ELF_SHT_SYMTAB){
			long link=w32(sh+24);
			symoff=off; symsz=sz;
			if(link<shnum){ long ss=shoff+link*shentsize; if(ss+40<=FLEN) stroff=w32(ss+16); }
		}
	}

	/* A linked image (ld's ELF for NetBSD/OpenBSD) has NO section headers --
	 * only PT_LOAD program segments, and no symbol table.  Take the segments
	 * from the program header instead: the executable LOAD is text, the
	 * writable one data (its memsz beyond filesz is bss).  The executable LOAD
	 * maps from its p_offset -- often file 0, which includes the ELF header and
	 * the program-header table.  Skip EXACTLY that preamble (its end is
	 * phoff + phnum*phentsize), not "up to the entry": the entry is only one
	 * point, and code placed before it must still be disassembled.  markcode's
	 * entry-following and linear sweep then sort code from data over the rest. */
	if(txsh<0){
		long phoff=w32(28); int phentsize=w16(42), phnum=w16(44), p;
		uint32_t hdrend = (uint32_t)phoff + (uint32_t)phnum*(uint32_t)phentsize;
		for(p=0;p<phnum;p++){
			long ph=phoff+(long)p*phentsize; uint32_t pt,poff,pva,pfsz,pmsz,pfl;
			if(ph+32>FLEN) break;
			pt=w32(ph); poff=w32(ph+4); pva=w32(ph+8);
			pfsz=w32(ph+16); pmsz=w32(ph+20); pfl=w32(ph+24);
			if(pt!=1 /*PT_LOAD*/) continue;
			if((pfl&1 /*PF_X*/) && text_sz==0){
				uint32_t pre = (poff<hdrend) ? hdrend-poff : 0;
				if(pre>pfsz) pre=pfsz;
				text_off=poff+pre; text_sz=pfsz-pre; text_addr=pva+pre;
			} else if((pfl&2 /*PF_W*/) && data_sz==0){
				data_off=poff; data_sz=pfsz; data_addr=pva;
				bss_sz=(long)pmsz-(long)pfsz;
			}
		}
	}

	Tbase=text_off; Tsize=text_sz; Dbase=data_off; Dsize=data_sz; Bsz=bss_sz;
	/* Data/bss base in das's text-relative space.  A relocatable object has all
	 * sections at addr 0 (data_addr==text_addr), and das lays them out
	 * contiguously (Daddr=Tsize); a linked image gives real vaddrs, so the base
	 * is the true gap data_vaddr-text_vaddr -- which for our own page-contiguous
	 * ld equals Tsize, and for a third-party ELF with a segment gap does not. */
	Daddr = (data_sz && data_addr>text_addr) ? (uint32_t)(data_addr-text_addr) : (uint32_t)text_sz;
	Baddr = (bss_sz  && bss_addr >text_addr) ? (uint32_t)(bss_addr -text_addr) : Daddr+(uint32_t)data_sz;
	NAuxSet=0;

	/* symbols, in file order (reloc indices reference this order) */
	nsym = symsz/16;
	free(Sym); Sym=xmalloc(((size_t)nsym+1)*sizeof(struct sym)); NSym=0;
	symseg=xmalloc(((size_t)nsym+1)*sizeof(int));
	for(i=0;i<nsym;i++){
		long r=symoff+(long)i*16;
		uint32_t nameoff, val; int info, shndx, bind, styp, ntype, seg; uint32_t nval;
		char *nm;
		if(r+16>FLEN) break;
		nameoff=w32(r); val=w32(r+4); info=w8(r+12); shndx=(int)w16(r+14);
		bind=info>>4; styp=info&0xf;
		nm = (nameoff && stroff+(long)nameoff<FLEN) ? (char*)&F[stroff+nameoff] : "";
		seg=0; nval=val; ntype=N_UNDF;
		if(shndx==txsh){ ntype=N_TEXT; nval=val-(uint32_t)text_addr;		 seg=N_TEXT; }
		else if(shndx==dtsh){ ntype=N_DATA; nval=val-(uint32_t)data_addr+Daddr; seg=N_DATA; }
		else if(shndx==bssh){ ntype=N_BSS;  nval=val-(uint32_t)bss_addr+Baddr; seg=N_BSS; }
		if(bind==1 /*STB_GLOBAL*/ || shndx==0 /*undefined*/) ntype|=N_EXT;
		Sym[NSym].name = nm[0] ? strdup(nm) : "";
		Sym[NSym].type = ntype; Sym[NSym].value = nval; Sym[NSym].dup=0;
		symseg[NSym] = (styp==ELF_STT_SECTION) ? seg : 0;
		NSym++;
	}

	/* relocations: RELA (12-byte) for .text and .data -> das's rel[].  A reloc
	 * against a section symbol is das's non-external form (symnum = the
	 * segment, target found by address); against a named symbol it is external
	 * (symnum = the symbol index, used by name). */
	{
		struct rel *tr=0,*dr=0; int nt=0,nd=0;
		for(i=0;i<shnum;i++){
			long sh=shoff+(long)i*shentsize; uint32_t ty,off,sz,inf; int cnt,which,k;
			struct rel *rv;
			if(sh+40>FLEN) break;
			ty=w32(sh+4); if(ty!=ELF_SHT_RELA) continue;
			off=w32(sh+16); sz=w32(sh+20); inf=w32(sh+28); /* sh_info -> target section */
			if((long)inf==txsh) which=0; else if((long)inf==dtsh) which=1; else continue;
			cnt=sz/12; rv=cnt>0?xmalloc((size_t)cnt*sizeof(struct rel)):0;
			for(k=0;k<cnt;k++){
				long r=off+(long)k*12; uint32_t roff,rinfo; int sym,rt;
				if(r+12>FLEN) break;
				roff=w32(r); rinfo=w32(r+4);
				sym=rinfo>>8; rt=rinfo&0xff;
				rv[k].addr=roff;
				rv[k].pcrel=(rt>=4);		 /* R_VAX_PC32/16/8 = 4/5/6 */
				rv[k].len=2-((rt-1)%3);		 /* 32->2 16->1 8->0 */
				if(sym>=0 && sym<NSym && symseg[sym]){ rv[k].ext=0; rv[k].symnum=symseg[sym]; }
				else { rv[k].ext=1; rv[k].symnum=sym; }
			}
			if(which==0){ tr=rv; nt=cnt; } else { dr=rv; nd=cnt; }
		}
		Trel=tr; NTrel=nt; Drel=dr; NDrel=nd;
	}
	HasReloc = NTrel||NDrel;
	free(symseg);

	{	/* flag names defined at >1 address (unusable as labels), as do_object does */
		int a,b,*ord;
		for(i=0;i<NSym;i++) Sym[i].dup=0;
		if(Asm && NSym>1){
			ord=malloc(NSym*sizeof(int));
			for(i=0;i<NSym;i++) ord[i]=i;
			qsort(ord,NSym,sizeof(int),symcmp);
			for(a=0;a<NSym;a=b){ uint32_t v0=Sym[ord[a]].value; int diff=0;
				for(b=a;b<NSym && !strcmp(Sym[ord[b]].name,Sym[ord[a]].name);b++)
					if(Sym[ord[b]].value!=v0) diff=1;
				if(diff) for(i=a;i<b;i++) Sym[ord[i]].dup=1; }
			free(ord);
		}
	}

	{
		/* the entry, in das's 0-based text address (0 for a relocatable
		 * object, whose e_entry and .text sh_addr are both 0; the real
		 * offset for a linked image) -- markcode seeds its walk here. */
		long entry = (entry_va>=(uint32_t)text_addr) ? (long)(entry_va-(uint32_t)text_addr) : 0;
		Mark = text_sz>0 ? calloc(text_sz,1) : 0;
		Targ = text_sz>0 ? calloc(text_sz,1) : 0;
		markcode(Tbase, (uint32_t)text_sz, (uint32_t)entry, !HasReloc);
		DMark = data_sz>0 ? calloc(data_sz,1) : 0;
		markdata();
		LabelDone = NSym>0 ? calloc(NSym,1) : 0;

		fprintf(out, "%c %s  --  vax-bsd41-das%s [elf32-vax]\n",
			Asm?'#':';', stem, Asm?" -a (reassemblable)":" disassembly");
		fprintf(out, "%c text %ld  data %ld  bss %ld  (%d symbols)\n\n",
			Asm?'#':';', text_sz, data_sz, bss_sz, NSym);
		fprintf(out, ".text\n");
		disasm_text(Tbase, 0, (uint32_t)text_sz, out);
		if(data_sz){ fprintf(out, "\n.data\n"); disasm_data(Dbase, Daddr, (uint32_t)data_sz, out); }
		if(bss_sz){ if(!Asm) fprintf(out, "\n.bss\n"); dump_bss(Baddr, (uint32_t)bss_sz, out); }

		free(Mark); Mark=0; free(Targ); Targ=0;
		free(DMark); DMark=0; free(LabelDone); LabelDone=0;
		free(Trel); Trel=0; free(Drel); Drel=0;
	}
}

/* ---- driver ---------------------------------------------------------------- */
int main(int argc, char **argv)
{
	char *path, *stem, *p; int tostdout=0;
	FILE *f; long n;

	while(argc>1 && argv[1][0]=='-'){
		if(!strcmp(argv[1],"-p")) tostdout=1;
		else if(!strcmp(argv[1],"-a")) Asm=1;
		else if(!strcmp(argv[1],"-O")) { Objd=1; tostdout=1; }
		else { fprintf(stderr,"usage: das [-a] [-p] [-O] file\n"); return 1; }
		argc--; argv++;
	}
	if(argc!=2){ fprintf(stderr,"usage: das [-a] [-p] [-O] file\n"); return 1; }
	path=argv[1];
	if((f=fopen(path,"rb"))==NULL){ perror(path); return 1; }
	fseek(f,0,2); FLEN=ftell(f); fseek(f,0,0);
	/* One extra byte, kept 0: symbol names are used as interior pointers into
	 * F (an untrusted file), and the trailing NUL guarantees any such C string
	 * terminates inside the buffer even when the file's own string is not
	 * NUL-terminated before EOF. */
	F=xmalloc((size_t)FLEN+1); n=fread(F,1,FLEN,f); fclose(f); F[FLEN]=0;
	if(n!=FLEN){ fprintf(stderr,"%s: short read\n",path); return 1; }

	stem = (p=strrchr(path,'/')) ? p+1 : path;
	initoptab();

	if((FLEN>=(long)SARMAG && !memcmp(F,ARMAG,SARMAG)) || old_archive()){
		do_archive(stem, tostdout);
	} else if(FLEN>=32 && (w32(0)==OMAGIC||w32(0)==NMAGIC||w32(0)==ZMAGIC||midmag(0,0))){
		do_aout_split(stem, tostdout);
	} else if(is_elf()){
		elf_object(stem);
	} else {
		fprintf(stderr,"%s: not a VAX a.out, ELF, object, or archive\n",path);
		return 1;
	}
	return 0;
}
