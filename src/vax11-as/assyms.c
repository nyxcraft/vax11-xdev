/* Copyright (c) 1980 Regents of the University of California */
static char sccsid[] = "@(#)assyms.c 4.6 11/5/80";
#include <stdio.h>
#include <ctype.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdint.h>
#include "as.h"
#include "asscan.h"
#include "assyms.h"

/*
 * assyms.c -- the symbol table, and the symbol/relocation output.
 *
 * Symbols live in chunks allocated from sbrk (Calloc/symalloc) and are found
 * through a segmented, dynamically extended hash table (lookup/htaballoc).
 * syminstall seeds it with every instruction and directive name.  Between the
 * passes, freezesymtab assigns final values, sortsymtab builds the by-segment
 * index used to walk them, and stabfix resolves debugger entries.  outrel
 * accumulates relocation records per segment in memory; closeoutrel and
 * symwrite write the relocation and symbol sections into the a.out.
 */

/*
 *	Managers for chunks of symbols allocated from calloc()
 *	We maintain a linked list of such chunks.
 *
 */
struct allocbox *allochead; /*head of chunk list*/
struct allocbox *alloctail; /*tail*/
struct allocbox *newbox;    /*for creating a new chunk*/
struct symtab *nextsym;	    /*next symbol free*/
int symsleft;		    /*slots left in current chunk*/

struct symtab **symptrs;
struct symtab **symdelim[NLOC + NLOC + 1];
struct symtab **symptrub;
/*
 *	Managers for the dynamically extendable hash table
 */
struct hashdallop *htab;

struct instab *itab[NINST]; /*maps opcodes to instructions*/
/*
 *	Counts what went into the symbol table, so that the
 *	size of the symbol table can be computed.
 */
int nsyms;	/* total number in the symbol table */
int njxxx;	/* number of jxxx entrys */
int nforgotten; /* number of symbols erroneously entered */
int nlabels;	/* number of label entries */
int hshused;	/* number of hash slots used */

/*
 *	Managers of the symbol literal storage.
 *	If we have flexible names, then we allocate BUFSIZ long
 *	string, and pack strings into that.  Otherwise, we allocate
 *	symbol storage in fixed hunks NCPS long when we allocate space
 *	for other symbol attributes.
 */
#ifdef FLEXNAMES
struct strpool *strplhead = 0;
#endif /* FLEXNAMES */

void
symtabinit(void)
{
	allochead = 0;
	alloctail = 0;
	nextsym = 0;
	symsleft = 0;
#ifdef FLEXNAMES
	strpoolalloc(); /* get the first strpool storage area */
#endif			/* FLEXNAMES */
	htab = 0;
	htaballoc(); /* get the first part of the hash table */
}

/*
 *	Install all known instructions in the symbol table
 */
void
syminstall(void)
{
	register struct instab *ip;
	register struct symtab **hp;
	register char *p1, *p2;

#ifdef FLEXNAMES
	for (ip = (struct instab *)instab; ip->s_name != 0; ip++) {
#else  /* not FLEXNAMES */
	for (ip = (struct instab *)instab; ip->s_name[0] != '\0'; ip++) {
#endif /* not FLEXNAMES */
		/* The .ffloat/.dfloat/.gfloat/.hfloat/.octa directives exist only
		 * in 4.1c+; when feat_new_float_directives is off leave them
		 * uninstalled so pre-4.1c gates report "Unrecognized instruction
		 * or directive" exactly as the genuine assembler does. */
		if (!feat_new_float_directives && ip->s_tag >= IFFLOAT && ip->s_tag <= IOCTA)
			continue;
		p1 = ip->s_name;
		p2 = yytext;
		while ((*p2++ = *p1++))
			;
		hp = lookup(0); /* 0 => don't install this*/
		if (*hp == NULL) {
			*hp = (struct symtab *)ip;
			if ((ip->s_tag != INSTn) && (ip->s_tag != INST0) && (ip->s_tag != 0))
				continue; /* was pseudo-op */
			itab[(ip->i_opcode & 0xFF) |
			     ((ip->s_pad[0] == (char)0xff) ? 0x200 : ip->s_pad[0] ? 0x100
										  : 0)] = ip;
		}
	}
} /*end of syminstall*/

/*
 *	Assign final values to symbols,
 *	and overwrite the index field with its relative position in
 *	the symbol table we give to the loader.
 */
extern struct exec hdr;

void
freezesymtab(void)
{
	register struct symtab *sp;
	long bs;
	register int relpos = 0;
	register struct symtab *ubsp;
	register struct allocbox *allocwalk;

	DECLITERATE(allocwalk, sp, ubsp)
	{
		if (sp->s_tag >= IGNOREBOUND)
			continue; /*totally ignore jxxx entries */
		/*
		 *	Ignore stabs, but give them a symbol table index
		 */
		if (sp->s_type & STABFLAG)
			goto assignindex;

		if ((sp->s_type & XTYPE) == XUNDEF)
			sp->s_type = XXTRN + XUNDEF;
		else if ((sp->s_type & XTYPE) == XDATA)
			sp->s_value += usedot[sp->s_index].e_xvalue;
		else if ((sp->s_type & XTYPE) == XTEXT)
			sp->s_value += usedot[sp->s_index].e_xvalue;
		else if ((sp->s_type & XTYPE) == XBSS) {
			bs = sp->s_value;
			sp->s_value = hdr.a_bss + datbase;
			hdr.a_bss += bs;
		}
	assignindex:
		if ((!sp->s_name || sp->s_name[0] != 'L') || (sp->s_tag != LABELID) || savelabels) /*then, we will write it later on*/
			sp->s_index = relpos++;
	}
}

/*
 *	For all of the stabs that had their final value undefined during pass 1
 *	and during pass 2 assign a final value.
 *	We have already given stab entrys a initial approximation
 *	when we constsructed the sorted symbol table.
 *	Iteration order doesn't matter.
 */
void
stabfix(void)
{
	register struct symtab *sp, **cosp;
	register struct symtab *p;

	SYMITERATE(cosp, sp)
	{
		if (sp->s_ptype && (sp->s_type & STABFLAG)) {
			p = sp->s_dest;
			sp->s_value = p->s_value;
			sp->s_index = p->s_index;
			sp->s_type = p->s_type;
		}
	}
}

char *
Calloc(int number, int size)
{
	register char *newstuff;
	long want;

	/*
	 *	number * size was computed in int and handed to sbrk.  The one
	 *	attacker-influenced caller is the symbol-pointer table
	 *	(Calloc(nsyms + 2, sizeof *symptrs)), so a source declaring
	 *	enough symbols could overflow that product; a negative result
	 *	would then have moved the break DOWN, releasing memory still in
	 *	use.  Reaching it needs a source large enough to exhaust the
	 *	machine first, but the arithmetic is undefined either way, so do
	 *	it in a width that cannot wrap and reject what will not fit.
	 */
	if (number < 0 || size < 0) {
		yyerror("Internal error: negative allocation request");
		delexit();
	}

	want = (long)number * (long)size;

	if (want > (long)0x7fffffff) {
		yyerror("Allocation of %ld bytes is too large", want);
		delexit();
	}

	newstuff = (char *)sbrk((intptr_t)want);

	if (newstuff == (char *)-1) {
		yyerror("Ran out of Memory");
		delexit();
	}

	return (newstuff);
}

char *
ClearCalloc(int number, int size)
{
	register char *newstuff;		    /* r11 */
	register long length = (long)number * size; /* r10 -- see Calloc */

	newstuff = Calloc(number, size); /* validates the product */
#ifdef vax
	asm("movc5 $0, (r0), $0, r10, (r11)");
#else
	memset(newstuff, 0, length);
#endif
	return (newstuff);
}

struct symtab *
symalloc(void)
{
	if (symsleft == 0) {
		newbox = (struct allocbox *)ClearCalloc(1, ALLOCQTY);
		symsleft = SYMDALLOP;
		nextsym = &newbox->symslots[0];

		if (alloctail == 0) {
			allochead = alloctail = newbox;
		}
		else {
			alloctail->nextalloc = newbox;
			alloctail = newbox;
		}
	}

	--symsleft;
	++nsyms;
	return (nextsym++);
}

#ifdef FLEXNAMES
void
strpoolalloc(void)
{
	register struct strpool *new;

	new = (struct strpool *)Calloc(1, sizeof(struct strpool));
	new->str_nalloc = 0;
	new->str_next = strplhead;
	strplhead = new;
}

#endif /* FLEXNAMES */

int
symcmp(const void *Pptr, const void *Qptr) /* a qsort comparator */
{
	register struct symtab *p = *(struct symtab *const *)Pptr;
	register struct symtab *q = *(struct symtab *const *)Qptr;

	if (p->s_index < q->s_index)
		return (-1);

	if (p->s_index > q->s_index)
		return (1);

	if (p->s_value < q->s_value)
		return (-1);

	if (p->s_value > q->s_value)
		return (1);
	/*
	 *	Force jxxx entries to virtually preceed labels defined
	 *	to follow the jxxxx instruction, so that bumping the
	 *	jxxx instruction correctly fixes up the following labels
	 */
	if (p->s_tag >= IGNOREBOUND) /*p points to a jxxx*/
		return (-1);

	if (q->s_tag >= IGNOREBOUND)
		return (1);
	/*
	 *	both are now just plain labels; the relative order doesn't
	 *	matter.  Both can't be jxxxes, as they would have different
	 *	values.
	 */
	return (0);
} /*end of symcmp*/

/*
 *	We construct the auxiliary table of pointers, symptrs and
 *	symdelim
 *	We also assign preliminary values to stab entries that did not yet
 *	have an absolute value (because they initially referred to
 *	forward references). We don't worry about .stabds, as they
 *	already have an estimated final value
 */

void
sortsymtab(void)
{
	register struct symtab *sp;
	register struct symtab **cowalk;
	register struct allocbox *allocwalk;
	struct symtab *ubsp;
	int segno;
	int slotno;
	int symsin; /*number put into symptrs*/

	symptrs = (struct symtab **)Calloc(nsyms + 2, sizeof *symptrs);
	/*
	 *	Allocate one word at the beginning of the symptr array
	 *	so that backwards scans through the symptr array will
	 *	work correctly while scanning through the zeroth segment
	 */
	*symptrs++ = 0;
	cowalk = symptrs;
	symsin = 0;
	DECLITERATE(allocwalk, sp, ubsp)
	{
		if (sp->s_ptype && (sp->s_type & STABFLAG)) {
			sp->s_value = sp->s_dest->s_value;
			sp->s_index = sp->s_dest->s_index;
		}

		if (symsin >= nsyms)
			yyerror("INTERNAL ERROR: overfilled symbol table indirection table");
		*cowalk++ = sp;
		symsin++;
	}

	if (symsin != nsyms)
		yyerror("INTERNAL ERROR: installed %d syms, should have installed %d",
			symsin, nsyms);
	symptrub = &symptrs[nsyms];
	qsort(symptrs, nsyms, sizeof *symptrs, symcmp);
	symdelim[0] = symptrs;

	for (cowalk = symptrs, sp = *cowalk, segno = 0, slotno = 1;
	     segno < NLOC + NLOC;
	     segno++, slotno++) {
		for (; sp && sp->s_index == segno; sp = *++cowalk)
			;
		symdelim[slotno] = cowalk; /*forms the ub delimeter*/
	}
} /*end of sortsymtab*/

#ifdef DEBUG
dumpsymtab()
{
	register int segno;
	register struct symtab *sp, **cosp, *ub;
	char *tagstring();

	printf("Symbol Table dump:\n");

	for (segno = 0; segno < NLOC + NLOC; segno++) {
		printf("Segment number: %d\n", segno);
		SEGITERATE(segno, 0, 0, cosp, sp, ub, ++)
		{
#ifdef FLEXNAMES
			printf("\tSeg: %d \"%s\" value: %d index: %d tag %s\n",
			       segno, sp->s_name,
			       sp->s_value, sp->s_index,
			       tagstring(sp->s_tag));
#else  /* not FLEXNAMES */
			printf("\tSeg: %d \"%*.*s\" value: %d index: %d tag %s\n",
			       segno, NCPS, NCPS, sp->s_name,
			       sp->s_value, sp->s_index,
			       tagstring(sp->s_tag));
#endif /* not FLEXNAMES */
			printf("\t\ttype: %d jxbump %d jxfear: %d\n",
			       sp->s_type, sp->s_jxbump, sp->s_jxfear);
		}

		printf("\n\n");
	}
}

static char tagbuff[4];

char *
tagstring(tag)
unsigned char tag;

{
	switch (tag) {
	case JXACTIVE:
		return ("active");
	case JXNOTYET:
		return ("notyet");
	case JXALIGN:
		return ("align");
	case JXQUESTIONABLE:
		return ("jxquestionable");
	case JXINACTIVE:
		return ("inactive");
	case JXTUNNEL:
		return ("tunnel");
	case OBSOLETE:
		return ("obsolete");
	case IGNOREBOUND:
		return ("ignorebound");
	case STABFLOATING:
		return ("stabfloating");
	case STABFIXED:
		return ("stabfixed");
	case LABELID:
		return ("labelid");
	case OKTOBUMP:
		return ("oktobump");
	case ISET:
		return ("iset");
	case ILSYM:
		return ("ilsym");
	default:
		sprintf(tagbuff, "%d", tag);
		return (tagbuff);
	}
}

#endif /* DEBUG */

void
htaballoc(void)
{
	register struct hashdallop *new;

	new = (struct hashdallop *)ClearCalloc(1, sizeof(struct hashdallop));

	if (htab == 0)
		htab = new;
	else { /* add AFTER the 1st slot */
		new->h_next = htab->h_next;
		htab->h_next = new;
	}
}

#define HASHCLOGGED (NHASH / 2)

/*
 *	Lookup a symbol stored in extern yytext.
 *	All strings passed in via extern yytext had better have
 *	a trailing null.  Strings are placed in yytext for hashing by
 *	syminstall() and by yylex();
 *
 *	We take pains to avoid function calls; this functdion
 *	is called quite frequently, and the calls overhead
 *	in the vax contributes significantly to the overall
 *	execution speed of as.
 */
struct symtab **
lookup(int instflg) /* instflg 0: do not install */
{
	static int initialprobe;
	register struct symtab **hp;
	register char *from;
	register char *to;
	register int len;
	register int nprobes;
	static struct hashdallop *hdallop;
	static struct symtab **emptyslot;
	static struct hashdallop *emptyhd;
	static struct symtab **hp_ub;

	emptyslot = 0;

	for (nprobes = 0, from = yytext;
	     *from;
	     nprobes <<= 2, nprobes += *from++)
		continue;
	nprobes += from[-1] << 5;
	nprobes %= NHASH;

	if (nprobes < 0)
		nprobes += NHASH;

	initialprobe = nprobes;
	nhashed++; /* -C: hash-table access */
	for (hdallop = htab; hdallop != 0; hdallop = hdallop->h_next) {
		for (hp = &(hdallop->h_htab[initialprobe]),
		    nprobes = 1,
		    hp_ub = &(hdallop->h_htab[NHASH]);
		     (*hp) && (nprobes < NHASH);
		     hp += nprobes,
		    hp -= (hp >= hp_ub) ? NHASH : 0,
		    nprobes += 2) {
			from = yytext;
			to = (*hp)->s_name;
#ifndef FLEXNAMES
			for (len = 0; (len < NCPS) && *from; len++)
				if (*from++ != *to++)
					goto nextprobe;
			if (len >= NCPS) /*both are maximal length*/
				return (hp);
			if (*to == 0) /*assert *from == 0*/
				return (hp);
#else  /* FLEXNAMES */
			while (*from && *to)
				if (*from++ != *to++)
					goto nextprobe;
			if (*to == *from) /*assert both are == 0*/
				return (hp);
#endif /* FLEXNAMES */

		nextprobe:
			nhcollisions++; /* -C: probe collision */
		}

		if (*hp == 0 && emptyslot == 0 &&
		    hdallop->h_nused < HASHCLOGGED) {
			emptyslot = hp;
			emptyhd = hdallop;
		}
	}

	if (emptyslot == 0) {
		htaballoc();
		hdallop = htab->h_next; /* aren't we smart! */
		hp = &hdallop->h_htab[initialprobe];
	}
	else {
		hdallop = emptyhd;
		hp = emptyslot;
	}

	if (instflg) {
		nentered++; /* -C: symbol installed */
		*hp = symalloc();
		hdallop->h_nused++;
#ifndef FLEXNAMES
		for (len = 0, from = yytext, to = (*hp)->s_name; (len < NCPS); len++)
			if ((*to++ = *from++) == '\0')
				break;
#else  /* FLEXNAMES */
		for (from = yytext, len = 1; *from++; len++)
			continue;

		if (len >= (STRPOOLDALLOP - strplhead->str_nalloc))
			strpoolalloc();

		for ((*hp)->s_name = to = strplhead->str_names + strplhead->str_nalloc, from = yytext;
		     ((*to++ = *from++) != '\0');)
			continue;
		strplhead->str_nalloc += len;
#endif /* FLEXNAMES */
	}

	return (hp);
} /*end of lookup*/

#ifdef FLEXNAMES
char *
savestr(char *str)
{
	register int len;
	register char *from, *to;
	char *res;

	for (from = str, len = 1; *from++; len++)
		continue;

	if (len >= (STRPOOLDALLOP - strplhead->str_nalloc))
		strpoolalloc();

	for (res = to = strplhead->str_names + strplhead->str_nalloc, from = str;
	     ((*to++ = *from++) != '\0');)
		continue;
	strplhead->str_nalloc += len;
	return (res);
}

#endif /* FLEXNAMES */

/*
 *	The relocation information is saved internally in an array of
 *	lists of relocation buffers.  The relocation buffers are
 *	exactly the same size as a token buffer; if we use VM for the
 *	temporary file we reclaim this storage, otherwise we create
 *	them by mallocing.
 */
#define RELBUFLG TOKBUFLG
#define NRELOC ((TOKBUFLG -                                     \
		 (sizeof(int) + sizeof(struct relbufdesc *))) / \
		(sizeof(struct relocation_info)))

struct relbufdesc {
	int rel_count;
	struct relbufdesc *rel_next;
	struct relocation_info rel_reloc[NRELOC];
};

extern struct relbufdesc *tok_free;
#define rel_free tok_free
static struct relbufdesc *rel_temp;
struct relocation_info r_can_1PC;
struct relocation_info r_can_0PC;

void
initoutrel(void)
{
	r_can_0PC.r_address = 0;
	r_can_0PC.r_symbolnum = 0;
	r_can_0PC.r_pcrel = 0;
	r_can_0PC.r_length = 0;
	r_can_0PC.r_extern = 0;

	r_can_1PC = r_can_0PC;
	r_can_1PC.r_pcrel = 1;
}

void
outrel(register struct exp *xp, int reloc_how) /* reloc_how: TYPB..TYPD + (possibly) RELOC_PCREL */
{
	struct relocation_info reloc;
	register int x_type_mask;
	int pcrel;

	x_type_mask = xp->e_xtype & ~XFORW;
	pcrel = reloc_how & RELOC_PCREL;
	reloc_how &= ~RELOC_PCREL;

	if (bitoff & 07)
		yyerror("Padding error");

	if (x_type_mask == XUNDEF)
		yyerror("Undefined reference");

	if ((x_type_mask != XABS) || pcrel) {
		/* pre-4.0 (3BSD/32V) permitted relocating a float/double/quad */
		if (!feat_float_reloc && ty_NORELOC[reloc_how])
			yyerror("Illegal Relocation of float, double or quad.");
		reloc = pcrel ? r_can_1PC : r_can_0PC;
		reloc.r_address = dotp->e_xvalue -
				  ((dotp < &usedot[NLOC] || readonlydata) ? 0 : datbase);
		reloc.r_length = ty_nlg[reloc_how];

		switch (x_type_mask) {
		case XXTRN | XUNDEF:
			reloc.r_symbolnum = xp->e_xname->s_index;
			reloc.r_extern = 1;
			break;
		default:
			if (readonlydata && (x_type_mask & ~XXTRN) == XDATA)
				x_type_mask = XTEXT | (x_type_mask & XXTRN);
			reloc.r_symbolnum = x_type_mask;
			break;
		}

		if ((relfil == 0) || (relfil->rel_count >= NRELOC)) {
			if (rel_free) {
				rel_temp = rel_free;
				rel_free = rel_temp->rel_next;
			}
			else {
				rel_temp = (struct relbufdesc *)
					Calloc(1, sizeof(struct relbufdesc));
			}

			rel_temp->rel_count = 0;
			rel_temp->rel_next = relfil;
			relfil = rusefile[dotp - &usedot[0]] = rel_temp;
		}

		relfil->rel_reloc[relfil->rel_count++] = reloc;
	}

	/*
	 *	write the unrelocated value to the text file
	 *
	 *	The original wrote ty_nbyte bytes starting at &e_xvalue --
	 *	on an ILP32 VAX that lays the 8 bytes of a float/quad out as
	 *	the two adjacent 4-byte longs e_xvalue,e_yvalue.  On an LP64
	 *	host e_xvalue alone is 8 bytes, so that write emitted the
	 *	WRONG second longword for TYPD/TYPQ (the high half of
	 *	e_xvalue -- under the vaxflt union layout, a duplicate of
	 *	the D_FLOATING most-significant word).  Write each 32-bit
	 *	piece explicitly; plain 1/2/4-byte integers still come from
	 *	the low bytes of e_xvalue, which little-endian bwrite gets
	 *	right unchanged.
	 */
	dotp->e_xvalue += ty_nbyte[reloc_how];

	if (pcrel)
		xp->e_xvalue -= dotp->e_xvalue;

	if (reloc_how == TYPD) {
		uint32_t w = ((union Double *)xp)->vaxflt.vf_dmsw;

		bwrite((char *)&w, 4, txtfil);
		w = ((union Double *)xp)->vaxflt.vf_dlsw;
		bwrite((char *)&w, 4, txtfil);
	}
	else if (reloc_how == TYPF) {
		uint32_t w = ((union Double *)xp)->vaxflt.vf_single;

		bwrite((char *)&w, 4, txtfil);
	}
	else if (reloc_how == TYPQ) {
		uint32_t w = (uint32_t)xp->e_xvalue;

		bwrite((char *)&w, 4, txtfil);
		w = (uint32_t)xp->e_yvalue;
		bwrite((char *)&w, 4, txtfil);
	}
	else
		bwrite((char *)&(xp->e_xvalue), ty_nbyte[reloc_how], txtfil);
}

/*
 *	Flush out all of the relocation information.
 *	Note that the individual lists of buffers are in
 *	reverse order, so we must reverse them
 */
off_t
closeoutrel(BFILE *relocfile)
{
	int locindex;

	trsize = 0;

	for (locindex = 0; locindex < NLOC; locindex++) {
		trsize += Closeoutrel(rusefile[locindex], relocfile);
	}

	drsize = 0;

	for (locindex = 0; locindex < NLOC; locindex++) {
		drsize += Closeoutrel(rusefile[NLOC + locindex], relocfile);
	}

	return (trsize + drsize);
}

u_long
Closeoutrel(struct relbufdesc *relfil, BFILE *relocfile)
{
	u_long tail;

	if (relfil == 0)
		return (0L);
	tail = Closeoutrel(relfil->rel_next, relocfile);
	bwrite((char *)&relfil->rel_reloc[0],
	       relfil->rel_count * sizeof(struct relocation_info),
	       relocfile);
	return (tail + relfil->rel_count * sizeof(struct relocation_info));
}

#define NOUTSYMS (nsyms - njxxx - nforgotten - (savelabels ? 0 : nlabels))

/*
 *	Pre-4.0 (3BSD/32V) on-disk symbol entry: 8-char inline name +
 *	type(1) + other(1) + desc(2) + value(4) = 16 bytes, no string table.
 *	Emitted only under --std=3bsd (see symwrite).
 */
#define OLD_NCPS 8
#define OLD_NLIST_SIZE 16

int
sizesymtab(void)
{
	return ((feat_symtab_inline ? OLD_NLIST_SIZE : DISK_NLIST_SIZE) * NOUTSYMS);
}

#ifdef FLEXNAMES
/*
 *	We write out the flexible length character strings for  names
 *	in two stages.
 *	1)	We have always! maintain a fixed sized name list entry;
 *	the string is indexed by a four byte quantity from the beginning
 *	of the string pool area.  Index 0 is reserved, and indicates
 *	that there is no associated string. The first valid index is 4.
 *	2)	 We concatenate together and write all of the strings
 *	in the string pool at the end of the name list. The first
 *	four bytes in the string pool are indexed only by 0 (see above);
 *	they contain the total number of bytes in the string pool.
 */
#endif /* FLEXNAMES */

/*
 *	Write out n symbols to file f, beginning at p
 *	ignoring symbols that are obsolete, jxxx instructions, and
 *	possibly, labels
 */

void
symwrite(BFILE *symfile)
{
	int symsout; /*those actually written*/
	int symsdesired = NOUTSYMS;
	register struct symtab *sp, *ub;
	struct nlist_disk dnm; /* packed 12-byte on-disk entry */
#ifdef FLEXNAMES
	char *name; /* temp to save the name */
	int32_t stroff = DISK_OFF_SIZE;
	/*
	 *	We use sp->s_index to hold the length of the
	 *	name; it isn't used for anything else
	 */
#endif /* FLEXNAMES */

	register struct allocbox *allocwalk;

	if (feat_symtab_inline) {
		/*
		 *	Pre-4.0 (3BSD/32V) symbol table: a flat array of
		 *	16-byte entries with the 8-char name stored inline
		 *	(null-padded, truncated to 8), and NO trailing string
		 *	table.  Bytes are packed little-endian by hand so this
		 *	path needs no on-disk struct and no string.h.
		 */
		unsigned char rec[OLD_NLIST_SIZE];
		register char *np;
		register int i;

		symsout = 0;
		DECLITERATE(allocwalk, sp, ub)
		{
			if (sp->s_tag >= IGNOREBOUND)
				continue;

			if (sp->s_name && (sp->s_name[0] == 'L') && (sp->s_tag == LABELID) && !savelabels)
				continue;
			symsout++;
			sp->s_type = (sp->s_ptype != 0) ? sp->s_ptype : (sp->s_type & (~XFORW));

			if (readonlydata && (sp->s_type & ~N_EXT) == N_DATA)
				sp->s_type = N_TEXT | (sp->s_type & N_EXT);

			for (i = 0; i < OLD_NLIST_SIZE; i++)
				rec[i] = 0;
			np = sp->s_name; /* inline name, null-padded */
			for (i = 0; np && i < OLD_NCPS && np[i]; i++)
				rec[i] = np[i];
			rec[8] = sp->s_type;	     /* n_type  */
			rec[9] = sp->s_other;	     /* n_other */
			rec[10] = sp->s_desc & 0xff; /* n_desc  (LE) */
			rec[11] = (sp->s_desc >> 8) & 0xff;
			rec[12] = sp->s_value & 0xff; /* n_value (LE) */
			rec[13] = (sp->s_value >> 8) & 0xff;
			rec[14] = (sp->s_value >> 16) & 0xff;
			rec[15] = (sp->s_value >> 24) & 0xff;
			bwrite((char *)rec, OLD_NLIST_SIZE, symfile);
		}

		if (symsout != symsdesired)
			yyerror("INTERNAL ERROR: Wrote %d symbols, wanted to write %d symbols\n",
				symsout, symsdesired);
		return;
	}

	symsout = 0;
	DECLITERATE(allocwalk, sp, ub)
	{
		if (sp->s_tag >= IGNOREBOUND)
			continue;

		if (sp->s_name && (sp->s_name[0] == 'L') && (sp->s_tag == LABELID) && !savelabels)
			continue;
		symsout++;

#ifdef FLEXNAMES
		name = sp->s_name; /* save pointer */
		if (name && (sp->s_index = strlen(name)) != 0) {
			sp->s_nmx = stroff; /* clobber pointer */
			stroff += sp->s_index + 1;
		}
		else {
			sp->s_index = 0; /* NULL/empty name: no string-table entry */
			sp->s_nmx = 0;	 /* clobber pointer */
		}

#endif
		sp->s_type = (sp->s_ptype != 0) ? sp->s_ptype : (sp->s_type & (~XFORW));

		if (readonlydata && (sp->s_type & ~N_EXT) == N_DATA)
			sp->s_type = N_TEXT | (sp->s_type & N_EXT);
		/*
		 * struct nlist's n_un union holds a char * in-core, forcing
		 * 8-byte alignment (and size) on LP64 hosts; writing it
		 * directly would both mismatch the true 12-byte VAX on-disk
		 * layout and leak whatever stale pointer bytes are sitting
		 * in the union's upper half. Pack into nlist_disk first.
		 */
		dnm.nd_strx = sp->s_nmx;
		dnm.nd_type = sp->s_type;
		dnm.nd_other = sp->s_other;
		dnm.nd_desc = sp->s_desc;
		dnm.nd_value = sp->s_value;
		bwrite((char *)&dnm, DISK_NLIST_SIZE, symfile);
#ifdef FLEXNAMES
		sp->s_name = name; /* restore pointer */
#endif				   /* FLEXNAMES */
	}

	if (symsout != symsdesired)
		yyerror("INTERNAL ERROR: Wrote %d symbols, wanted to write %d symbols\n",
			symsout, symsdesired);
#ifdef FLEXNAMES
	/*
	 *	Pass 2 through the string pool
	 */
	symsout = 0;
	bwrite((char *)&stroff, DISK_OFF_SIZE, symfile);
	stroff = DISK_OFF_SIZE;
	symsout = 0;
	DECLITERATE(allocwalk, sp, ub)
	{
		if (sp->s_tag >= IGNOREBOUND)
			continue;

		if (sp->s_name && (sp->s_name[0] == 'L') && (sp->s_tag == LABELID) && !savelabels)
			continue;
		sp->s_index = sp->s_name ? strlen(sp->s_name) : 0;

		if (sp->s_index)
			bwrite(sp->s_name, sp->s_index + 1, symfile);
	}

#endif /* FLEXNAMES */
}
