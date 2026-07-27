/* Copyright (c) 1980 Regents of the University of California */
static char sccsid[] = "@(#)asscan.c 4.6 9/8/80";
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdint.h>
#include "as.h"
#include "asscan.h"
#include "assyms.h"
#include "vaxfp.h"     /* bit-exact VAX F/D softfloat */
#include "vaxatof.h"   /* 3BSD libc atof() reproduction (--std=3bsd) */
#include "vaxatof41.h" /* 4.1BSD libc atof() reproduction (default) */

/*
 * asscan.c -- the character scanner: source text to the interpass token stream.
 *
 * scan_dot_s reads raw characters and packs typed tokens into fixed-size
 * buffers (struct tokbufdesc), which are written to the interpass temp file
 * or, with -V, kept chained in memory.  yylex hands those tokens back to the
 * parser in both passes, which is why the source is read only once.  Tokens
 * are packed unaligned on purpose -- see the pchar/gchar family of macros in
 * asscan.h -- so a buffer is a byte stream rather than a struct array.  Also
 * here: number and float literal conversion (through the softfloat engines in
 * vaxfp.h and vaxatof*.h), string escape decoding, and the cpp
 * '# line "file"' markers.
 */

/*
 *	NOTE:
 *		This version of the assembler does not use fread and fwrite
 *	for the token buffering.  The token buffers are integrals of BUFSIZ
 *	at all times, so we use direct read and write.  fread and fwrite
 *	as supplied from BTL in stdio are HORRENDOUSLY inefficient,
 *	as they use putchar for each character, nested two deep in loops.
 */
#define writeTEST(pointer, size, nelements, ioptr) \
	write(fileno(ioptr), pointer, nelements *size) != nelements *size

#define readTEST(pointer, size, nelements, ioptr) \
	read(fileno(ioptr), pointer, nelements *size) != nelements *size
/*
 *	Variables to manage the token buffering.
 *	We scan (lexically analyze) a large number of tokens, and
 *	then parse all of the tokens in the scan buffer.
 *	This reduces procedure call overhead when the parser
 *	demands a token, allows for an efficient reread during
 *	the second pass, and confuses the line number reporting
 *	for errors encountered in the scanner and in the parser.
 */
#define TOKDALLOP 8
struct tokbufdesc *bufstart; /*where the buffer list begins*/
struct tokbufdesc *buftail;  /*last one on the list*/
struct tokbufdesc *emptybuf; /*the one being filled*/
/*
 *	If we are using VM, during the second pass we reclaim the used
 *	token buffers for saving the relocation information
 */
struct tokbufdesc *tok_free; /* free pool */
struct tokbufdesc *tok_temp; /* temporary for doing list manipulation */
/*
 *	Other token buffer managers
 */
int bufno;		     /*which buffer number: 0,1 for tmp file*/
struct tokbufdesc tokbuf[2]; /*our initial increment of buffers*/
ptrall tokptr;		     /*where the current token comes from*/
ptrall tokub;		     /*the last token in the current token buffer*/

/*
 *	Variables to manage the string buffering
 *	declared in asscan.h.
 */
int strno;		  /*the current string being filled*/
struct strdesc strbuf[3]; /*the string buffers; the first for nulls*/
struct strdesc *strptr;	  /*current string buffer being filled*/

void
inittmpfile(void)
{
	if (passno == 1) {
		if (useVM) {
			bufstart = &tokbuf[0];
			buftail = &tokbuf[1];
			bufstart->tok_next = buftail;
			buftail->tok_next = 0;
		}

		tokbuf[0].tok_count = -1;
		tokbuf[1].tok_count = -1;
	}

	tok_temp = 0;
	tok_free = 0;
	bufno = 0;
	emptybuf = &tokbuf[bufno];
	tokptr = 0;
	tokub = 0;
}

void
closetmpfile(void)
{
	if (passno == 1) {
		if (useVM) {
			emptybuf->toks[emptybuf->tok_count++] = PARSEEOF;
		}
		else {
			/*
			 *	Clean up the buffers that haven't been
			 *	written out yet
			 */
			if (tokbuf[bufno ^ 1].tok_count >= 0) {
				lgtmpfile += sizeof *emptybuf; /* -C: interpass temp bytes */
				if (writeTEST((char *)&tokbuf[bufno ^ 1], sizeof *emptybuf, 1, tmpfil)) {
				badwrite:
					yyerror("Unexpected end of file writing the interpass tmp file");
					exit(2);
				}
			}

			/*
			 *	Ensure that we will read an End of file,
			 *	if there are more than one file names
			 *	in the argument list
			 */
			tokbuf[bufno].toks[tokbuf[bufno].tok_count++] = PARSEEOF;
			lgtmpfile += sizeof *emptybuf; /* -C: interpass temp bytes */
			if (writeTEST((char *)&tokbuf[bufno], sizeof *emptybuf, 1, tmpfil))
				goto badwrite;
		}
	} /*end of being pass 1*/
}

#define bstrlg(from, length)      \
	*(lgtype *)from = length; \
	from += sizeof(lgtype) + length

#define bstrfromto(from, to)                                          \
	*(lgtype *)from = (char *)to - (char *)from - sizeof(lgtype); \
	from += sizeof(lgtype) + (char *)to - (char *)from

#define eatstrlg(from) \
	from += sizeof(lgtype) + *(lgtype *)from

#define bskiplg(from, length)     \
	*(lgtype *)from = length; \
	from += sizeof(lgtype) + length

#define bskipfromto(from, to)                                               \
	*(lgtype *)from = (toktype *)to - (toktype *)from - sizeof(lgtype); \
	from += sizeof(lgtype) + (toktype *)to - (toktype *)from

#define eatskiplg(from) \
	from += sizeof(lgtype) + *(lgtype *)from

#ifdef DEBUG
ptrall firsttoken;
#endif /* DEBUG */

extern long yylval;   /*global communication with parser*/
static long Lastjxxx; /*this ONLY shuts up cc; see below*/

toktype
yylex(void)
{
	register ptrall bufptr;
	register toktype val;
	register struct exp *locxp;

	bufptr = tokptr; /*copy in the global value*/
top:
	if (bufptr < tokub) {
		gtoken(val, bufptr);

		switch (yylval = val) {
		case PARSEEOF:
			yylval = val = PARSEEOF;
			break;
		case BFINT:
		case INT:
			if (xp >= &explist[NEXP])
				yyerror("Too many expressions; try simplyfing");
			else
				locxp = xp++;
			glong(locxp->e_xvalue, bufptr);
			locxp->e_yvalue = 0;
		makevalue:
			locxp->e_xtype = XABS;
			locxp->e_xloc = 0;
			locxp->e_xname = NULL;
			yylval = (long)locxp;
			break;
		case FLTNUM:
			if (xp >= &explist[NEXP])
				yyerror("Too many expressions; try simplyfing");
			else
				locxp = xp++;
			gint(((union Double *)locxp)->vaxflt.vf_single, bufptr);
			gint(((union Double *)locxp)->vaxflt.vf_dmsw, bufptr);
			gint(((union Double *)locxp)->vaxflt.vf_dlsw, bufptr);
			goto makevalue;
		case QUAD:
			if (xp >= &explist[NEXP])
				yyerror("Too many expressions; try simplyfing");
			else
				locxp = xp++;
			glong(locxp->e_xvalue, bufptr);
			glong(locxp->e_yvalue, bufptr);
			yylval = val = INT;
			goto makevalue;
		case NAME:
			gptr(yylval, bufptr);
			lastnam = (struct symtab *)yylval;
			break;
		case SIZESPEC:
		case REG:
			gchar(yylval, bufptr);
			break;
		case INSTn:
		case INST0:
			/* stored as an int so the opcode is unsigned (no
			 * sign extension) and carries the 0xFD-escape
			 * (G/H) bit -- see the ptoken side. */
			gint(yylval, bufptr);
			break;
		case IJXXX:
			gint(yylval, bufptr); /* unsigned opcode (0xe9 etc. would sign-extend) */
			/* We can't cast Lastjxxx into (int *) here.. */
			gptr(Lastjxxx, bufptr);
			lastjxxx = (struct symtab *)Lastjxxx;
			break;
		case ILINESKIP:
			gint(yylval, bufptr);
			lineno += yylval;
			goto top;
		case SKIP:
			eatskiplg(bufptr);
			goto top;
		case VOID:
			goto top;
		case STRING:
			strptr = &strbuf[strno ^= 1];
			strptr->str_lg = *((lgtype *)bufptr);
			movestr(&strptr->str[0],
				(char *)bufptr + sizeof(lgtype),
				strptr->str_lg);
			eatstrlg(bufptr);
			yylval = (long)strptr;
			break;
		case ISTAB:
		case ISTABSTR:
		case ISTABNONE:
		case ISTABDOT:
		case IALIGN:
			gptr(yylval, bufptr);
			break;
		}

#ifdef DEBUG
		if (toktrace) {
			char *tok_to_name(int token);

			printf("P: %d T#: %4d, %s ",
			       passno, bufptr - firsttoken, tok_to_name(val));

			switch (val) {
			case INT:
				printf("val %d",
				       ((struct exp *)yylval)->e_xvalue);
				break;
			case BFINT:
				printf("val %d",
				       ((struct exp *)yylval)->e_xvalue);
				break;
			case QUAD:
				printf("val[msd] = 0x%x, val[lsd] = 0x%x.",
				       ((struct exp *)yylval)->e_xvalue,
				       ((struct exp *)yylval)->e_yvalue);
				break;
			case FLTNUM:
				printf("value %20.17f",
				       ((union Double *)yylval)->dvalue);
				break;
			case NAME:
				printf("\"%.8s\"",
				       ((struct symtab *)yylval)->s_name);
				break;
			case REG:
				printf(" r%d",
				       yylval);
				break;
			case IJXXX:
			case INST0:
			case INSTn:
				printf("%.8s",
				       itab[0x3FF & yylval]->s_name);
				break;
			case STRING:
				printf("length %d ",
				       ((struct strdesc *)yylval)->str_lg);
				printf("value\"%s\"",
				       ((struct strdesc *)yylval)->str);
				break;
			} /*end of the debug switch*/

			printf("\n");
		}

#endif /* DEBUG */
	}
	else { /* start a new buffer */
		if (useVM) {
			if (passno == 2) {
				tok_temp = emptybuf->tok_next;
				emptybuf->tok_next = tok_free;
				tok_free = emptybuf;
				emptybuf = tok_temp;
			}
			else {
				emptybuf = emptybuf->tok_next;
			}

			bufno += 1;

			if (emptybuf == 0) {
				struct tokbufdesc *newdallop;
				int i;

				if (passno == 2)
					goto badread;
				emptybuf = newdallop = (struct tokbufdesc *)
					Calloc(TOKDALLOP, sizeof(struct tokbufdesc));

				for (i = 0; i < TOKDALLOP; i++) {
					buftail->tok_next = newdallop;
					buftail = newdallop;
					newdallop += 1;
				}

				buftail->tok_next = 0;
			} /*end of need to get more buffers*/

			bufptr = &(emptybuf->toks[0]);

			if (passno == 1)
				scan_dot_s(emptybuf);
		}
		else { /*don't use VM*/
			bufno ^= 1;
			emptybuf = &tokbuf[bufno];
			bufptr = &(emptybuf->toks[0]);

			if (passno == 1) {
				/*
				 *	First check if there are things to write
				 *	out at all
				 */
				if (emptybuf->tok_count >= 0) {
					lgtmpfile += sizeof *emptybuf; /* -C: interpass temp bytes */
					if (writeTEST((char *)emptybuf, sizeof *emptybuf, 1, tmpfil)) {
					badwrite:
						yyerror("Unexpected end of file writing the interpass tmp file");
						exit(2);
					}
				}

				scan_dot_s(emptybuf);
			}
			else { /*pass 2*/
				if (readTEST((char *)emptybuf, sizeof *emptybuf, 1, tmpfil)) {
				badread:
					yyerror("Unexpected end of file while reading the interpass tmp file");
					exit(1);
				}
			}
		} /*end of using a real live file*/

		tokub = (char *)bufptr + emptybuf->tok_count;
#ifdef DEBUG
		firsttoken = bufptr;

		if (debug)
			printf("created buffernumber %d with %d tokens\n",
			       bufno, emptybuf->tok_count);
#endif /* DEBUG */
		goto top;
	} /*end of reading/creating a new buffer*/

	tokptr = bufptr; /*copy back the global value*/
	return (val);
} /*end of yylex*/

void
buildskip(register ptrall from, register ptrall to)
{
	int diff;
	register int frombufno;
	register struct tokbufdesc *middlebuf;
	/*
	 *	check if from and to are in the same buffer
	 *	from and to DIFFER BY AT MOST 1 buffer and to is
	 *	always ahead of from, with to being in the buffer emptybuf
	 *	points to.
	 *	The hard part here is accounting for the case where the
	 *	skip is to cross a buffer boundary; we must construct
	 *	two skips.
	 *
	 *	Figure out where the buffer boundary between from and to is
	 *	It's easy in VM, as buffers increase to high memory, but
	 *	w/o VM, we alternate between two buffers, and want
	 *	to look at the exact middle of the contiguous buffer region.
	 */
	middlebuf = useVM ? emptybuf : &tokbuf[1];
	if (((toktype *)from > (toktype *)middlebuf) ^ ((toktype *)to > (toktype *)middlebuf)) { /*split across a buffer boundary*/
		ptoken(from, SKIP);
		/*
		 *	Set the skip so it lands someplace beyond
		 *	the end of this buffer.
		 *	When we pull this skip out in the second pass,
		 *	we will temporarily move the current pointer
		 *	out beyond the end of the buffer, but immediately
		 *	do a compare and fail the compare, and then reset
		 *	all the pointers correctly to point into the next buffer.
		 */
		bskiplg(from, TOKBUFLG + 1);
		/*
		 *	Now, force from to be in the same buffer as to
		 */
		from = (toktype *)&(emptybuf->toks[0]);
	}

	/*
	 *	Now, to and from are in the same buffer
	 */
	if (from > to)
		yyerror("Internal error: bad skip construction");
	else {
		if ((diff = (toktype *)to - (toktype *)from) >=
		    (sizeof(toktype) + sizeof(lgtype) + 1)) {
			ptoken(from, SKIP);
			bskipfromto(from, to);
		}
		else {
			for (; diff > 0; --diff)
				ptoken(from, VOID);
		}
	}
}

void
movestr(register char *to, register char *from, register int lg)
{
	if (lg <= 0)
		return;

	do
		*to++ = *from++;
	while (--lg);
}

static int newfflag = 0;
static char *newfname;
int scanlineno; /*the scanner's linenumber*/

void
new_dot_s(char *namep)
{
	newfflag = 1;
	newfname = namep;
	dotsname = namep;
	lineno = 1;
	scanlineno = 1;
}

/*
 *	Maps characters to their use in assembly language
 */
#define EOFCHAR (-1)
#define NEEDCHAR (-2)

/* Hand-laid table: the column layout is the documentation. */
/* clang-format off */
readonly short type[] = {
	NEEDSBUF,		/*fill up the input buffer*/
	SCANEOF,		/*hit the hard end of file*/
	SP,	BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,   /*\0..^G*/
	BADCHAR,SP,	NL,	BADCHAR,BADCHAR,SP,	BADCHAR,BADCHAR,   /*BS..SI*/
	BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,   /*DLE..ETB*/
	BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,BADCHAR,   /*CAN..US*/
	SP,	ORNOT,	DQ,	SH,	LITOP,	REGOP,	AND,	SQ,  /*sp .. '*/
	LP,	RP,	MUL,	PLUS,	CM,	MINUS,	ALPH,	DIV, /*( .. /*/
	DIG,	DIG,	DIG,	DIG,	DIG,	DIG,	DIG,	DIG, /*0 .. 7*/
	DIG,	DIG,	COLON,	SEMI,	LSH,	BADCHAR,RSH,	BADCHAR, /*8 .. ?*/
	BADCHAR,ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,/*@ .. G*/
	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,/*H .. BADCHAR*/
	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,/*P .. V*/
	ALPH,	ALPH,	ALPH,	LB,	BADCHAR,RB,	XOR,	ALPH,/*W .. _*/
	SIZEQUOTE,ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,/*` .. g*/
	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,/*h .. o*/
	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,	ALPH,/*p .. v*/
	ALPH,	ALPH,	ALPH,	BADCHAR,IOR,	BADCHAR,TILDE,	BADCHAR,/*x .. del*/
};
/* clang-format on */

/*
 *	The table of possible uses for each character to test set inclusion.
 *	Different than the above table, which knows about tokens yylex
 *	is to return.
 */
#define HEXFLAG 01	 /* 'x' or 'X' */
#define HEXLDIGIT 02	 /* 'a' .. 'f' */
#define HEXUDIGIT 04	 /* 'A' .. 'F' */
#define ALPHA 010	 /* 'A' .. 'Z', 'a' .. 'z', '_'*/
#define DIGIT 020	 /* '0' .. '9' */
#define FLOATEXP 040	 /* 'd' 'e' 'D' 'E' */
#define SIGN 0100	 /* '+' .. '-'*/
#define REGDIGIT 0200	 /* '0' .. '5' */
#define SZSPECBEGIN 0400 /* 'b', 'B', 'l', 'L', 'w', 'W' */
#define POINT 01000	 /* '.' */
#define SPACE 02000	 /* '\t' or ' ' */
#define BSESCAPE 04000	 /* bnrtf */
#define STRESCAPE 010000 /* '"', '\\', '\n' */
#define OCTDIGIT 020000	 /* '0' .. '7' */
#define FLOATFLAG 040000 /* 'd','D','f','F' and 'g','G','h','H' (G/H_floating) */
			 /*after leading 0*/

/* Hand-laid table: the column layout is the documentation. */
/* clang-format off */
readonly short charsets[] = {
	0,	0,	0,	0,	0,	0,	0,	0,   /*\0..^G*/
	0,	SPACE,	STRESCAPE,0,	0,	0,	0,	0,   /*BS..SI*/
	0,	0,	0,	0,	0,	0,	0,	0,   /*DLE..ETB*/
	0,	0,	0,	0,	0,	0,	0,	0,   /*CAN..US*/
/* dollar is an alpha character */
	SPACE,	0,	STRESCAPE,0,	ALPHA,	0,	0,	0,   /*sp.. '*/
	0,	0,	0,	SIGN,	0,	SIGN,	POINT+ALPHA,0, /*( .. /*/
	DIGIT+REGDIGIT+OCTDIGIT,	DIGIT+REGDIGIT+OCTDIGIT,     /*0..1*/
	DIGIT+REGDIGIT+OCTDIGIT,	DIGIT+REGDIGIT+OCTDIGIT,     /*2..3*/
	DIGIT+REGDIGIT+OCTDIGIT,	DIGIT+REGDIGIT+OCTDIGIT,     /*4..5*/
	DIGIT+OCTDIGIT,			DIGIT+OCTDIGIT,		     /*6..7*/
	DIGIT,	DIGIT,	0,	0,	0,	0,	0,	0,   /*8..?*/
	0,							     /*@*/
	ALPHA+HEXUDIGIT,ALPHA+HEXUDIGIT+SZSPECBEGIN,		     /*A..B*/
	ALPHA+HEXUDIGIT,ALPHA+HEXUDIGIT+FLOATEXP+FLOATFLAG,	     /*C..D*/
	ALPHA+HEXUDIGIT+FLOATEXP,ALPHA+HEXUDIGIT+FLOATFLAG,	     /*E..F*/
	ALPHA+FLOATFLAG,					     /*G  (0g: G_floating literal)*/
	ALPHA+FLOATFLAG,	ALPHA,	ALPHA, 	ALPHA,		     /*H..K  (0h: H_floating literal)*/
	ALPHA+SZSPECBEGIN, 	ALPHA,	ALPHA,	ALPHA,		     /*L..O*/
	ALPHA,			ALPHA,	ALPHA,	ALPHA,		     /*P..S*/
	ALPHA,			ALPHA,	ALPHA,	ALPHA+SZSPECBEGIN,   /*T..W*/
	ALPHA+HEXFLAG,	ALPHA,	ALPHA,	0,STRESCAPE,0,	0,	ALPHA,/*X.._*/

	0,
	ALPHA+HEXLDIGIT,ALPHA+HEXLDIGIT+BSESCAPE+SZSPECBEGIN,	      /*a..b*/
	ALPHA+HEXLDIGIT,ALPHA+HEXLDIGIT+FLOATEXP+FLOATFLAG,	      /*c..d*/
	ALPHA+HEXLDIGIT+FLOATEXP,ALPHA+HEXLDIGIT+BSESCAPE+FLOATFLAG,  /*e..f*/
	ALPHA+FLOATFLAG,					      /*g  (0g: G_floating literal)*/
	ALPHA+FLOATFLAG,	ALPHA,	ALPHA,		ALPHA,	      /*h..k  (0h: H_floating literal)*/
	ALPHA+SZSPECBEGIN,	ALPHA,	ALPHA+BSESCAPE,	ALPHA,	      /*l..o*/
	ALPHA,			ALPHA,	ALPHA+BSESCAPE,	ALPHA,	      /*p..s*/
	ALPHA+BSESCAPE,		ALPHA,	ALPHA,		ALPHA+SZSPECBEGIN,/*t..w*/
	ALPHA+HEXFLAG,	ALPHA,	ALPHA,	0,0,	0,	0,	0,    /*x..del*/
0};
/* clang-format on */

/*
 *	charsets[] covers ASCII only, and the value handed to it comes from
 *	getchar(), which yields a plain (signed) char.  A source byte of 0x80
 *	or above therefore arrived as a negative index, as did the EOFCHAR and
 *	NEEDCHAR sentinels, and the table was read outside its bounds -- one
 *	stray high-bit byte, a UTF-8 character in a symbol say, was enough.
 *	Nothing outside ASCII belongs to any character class, so answer no:
 *	the caller then ends the token and the byte falls through to the
 *	BADCHAR path, which is where it belonged all along.
 *
 *	A function rather than a macro: call sites pass
 *	`INCHARSET((val = getchar()), ...)', so a macro naming its argument
 *	twice would read two characters where the code means to read one.
 */
#define NCHARSET 128

static inline int
INCHARSET(int val, int kind)
{
	return (unsigned)val < NCHARSET ? (charsets[val] & kind) : 0;
}

/*
 *	The same hazard on the dispatch table.  type[] is indexed biased by two
 *	so that the EOFCHAR (-1) and NEEDCHAR (-2) sentinels get the first two
 *	slots; a source byte of 0x80 or above, arriving as a negative char,
 *	indexed well below even those.  Anything outside the table's range is
 *	simply not a character this assembler accepts.
 */
static inline int
CHARTYPE(int val)
{
	return (val >= -2 && val < NCHARSET) ? (type + 2)[val] : BADCHAR;
}

static toktype oval = NL;

#define NINBUFFERS 2
#define INBUFLG NINBUFFERS *BUFSIZ + 2
/*
 *	We have two input buffers; the first one is reserved
 *	for catching the tail of a line split across a buffer
 *	boundary; the other one are used for snarfing a buffer
 *	worth of .s source.
 */
static char inbuffer[INBUFLG];
static char *InBufPtr = 0;

#ifdef getchar
#undef getchar
#endif
#define getchar() *inbufptr++

#ifdef ungetc
#undef ungetc
#endif
#define ungetc(char) *--inbufptr = char

/*
 *	fill the inbuffer from the standard input.
 *	Assert: there are always n COMPLETE! lines in the buffer area.
 *	Assert: there is always a \n terminating the last line
 *		in the buffer area.
 *	Assert: after the \n, there is an EOFCHAR (hard end of file)
 *		or a NEEDCHAR (end of buffer)
 *	Assert:	fgets always null pads the string it reads.
 *	Assert:	no ungetc's are done at the end of a line or at the
 *		beginning of a line.
 *
 *	We read a complete buffer of characters in one single read.
 *	We then back scan within this buffer to find the end of the
 *	last complete line, and force the assertions, and save a pointer
 *	to the incomplete line.
 *	The next call to fillinbuffer will move the unread characters
 *	to the end of the first buffer, and then read another two buffers,
 *	completing the cycle.
 */

static char p_swapped = '\0';
static char *p_start = &inbuffer[NINBUFFERS * BUFSIZ];
static char *p_stop = &inbuffer[NINBUFFERS * BUFSIZ];

char *
fillinbuffer(void)
{
	register char *to;
	register char *from;
	char *inbufptr;
	size_t carry;
	int nread;

	*p_start = p_swapped;
	carry = (size_t)(p_stop - p_start); /* unterminated tail of the last line */
	inbufptr = &inbuffer[1 * BUFSIZ] - carry;

	for (to = inbufptr, from = p_start; from < p_stop;)
		*to++ = *from++;
	/*
	 *	Now, go read two full buffers (hopefully)
	 */
	nread = read(fileno(stdin), &inbuffer[1 * BUFSIZ], (NINBUFFERS - 1) * BUFSIZ);

	/*
	 *	A failed read was not distinguished from end of file, so the
	 *	-1 became a negative buffer offset and the scan below then ran
	 *	off the front of inbuffer.  `as <a directory>' reached it and
	 *	dumped core.
	 */
	if (nread < 0) {
		yyerror("Read error on the source file");
		delexit();
	}

	if (nread == 0) {
		if (carry == 0)
			return (0); /* nothing buffered: a real end of file */

		/*
		 *	The file ended without a newline on its last line, so
		 *	that line is sitting in the carry area with no reader.
		 *	Hand it over now; the next call sees carry == 0 and
		 *	reports the end of file.  It used to be discarded here,
		 *	which silently dropped the final statement of any source
		 *	file that did not end in a newline -- no diagnostic, exit
		 *	status 0, and an object file quietly missing its last
		 *	instruction.
		 */
		p_stop = inbufptr + carry;
		*p_stop++ = '\n'; /* the newline the file did not have */
		p_start = p_stop;
		p_swapped = *p_start;
		*p_start = NEEDCHAR;
		return (inbufptr);
	}

	p_stop = from = &inbuffer[1 * BUFSIZ + nread];
	*from = '\0';

	/*
	 *	Back over the partial line, bounded by the start of the data.
	 *	The original loop had no lower bound and simply trusted that a
	 *	newline would turn up; when none did it walked off the front of
	 *	inbuffer.  Every file whose last line lacks a trailing newline
	 *	reached that -- three bytes of "nop" was enough.
	 */
	while (from > inbufptr && from[-1] != '\n')
		--from;

	if (from == inbufptr) {
		/*
		 *	No line boundary anywhere in the buffer.  A full buffer
		 *	means a single line longer than we can hold: the carry
		 *	forward would not fit below inbuffer[BUFSIZ] either, so
		 *	say so rather than truncate silently.
		 */
		if (nread == (NINBUFFERS - 1) * BUFSIZ) {
			yyerror("Source line longer than %d characters",
				(NINBUFFERS - 1) * BUFSIZ);
			delexit();
		}

		/*
		 *	Short read, so this is the end of the file and the tail
		 *	is the whole last line.  Terminate it and hand it over
		 *	with an empty carry-forward; the next call reads 0 and
		 *	reports the end of file.
		 */
		*p_stop++ = '\n';
		p_start = p_stop;
	}
	else {
		p_start = from;
	}

	p_swapped = *p_start;
	*p_start = NEEDCHAR; /* force assertion */
	return (inbufptr);
}

void
scan_dot_s(struct tokbufdesc *bufferbox)
{
	register long yylval; /*lexical value*/
	register toktype val; /*the value returned; the character read*/
	register int base;    /*the base of the number also counter*/
	register char *cp;
	register char *inbufptr;
	register struct symtab *op;
	register unsigned char tag;
	int forb;

	register ptrall bufptr; /*where to stuff tokens*/
	ptrall lgbackpatch;	/*where to stuff a string length*/
	ptrall bufub;		/*where not to stuff tokens*/
	register int maxstrlg;	/*how long a string can be*/
	long intval;		/*value of int*/
	char fltchr[64];	/*buffer for floating values*/
	union Double fltval;	/*floating value returned*/
	struct Quad quadval;	/*quad returned from immediate constant */
	int linescrossed;	/*when doing strings and comments*/

	bufptr = (toktype *)&(bufferbox->toks[0]);
	bufub = &(bufferbox->toks[AVAILTOKS]);

	inbufptr = InBufPtr;

	if (inbufptr == 0) {
		inbufptr = fillinbuffer();
		if (inbufptr == 0) { /*end of file*/
		endoffile:
			inbufptr = 0;
			ptoken(bufptr, PARSEEOF);
			goto done;
		}
	}

	if (newfflag) {
		char *nm = newfname;
		int nl = strlen(nm) + 1; /* the terminator is part of the token */

		/*
		 *	Every other producer of a STRING token clamps to
		 *	MAXSTRLG -- the DQ case below splits long .ascii text
		 *	across several tokens rather than emit an oversized one.
		 *	This one did not, so a long source pathname produced a
		 *	length no consumer could represent (str_lg was a signed
		 *	char) and the parser scribbled its terminator outside
		 *	UDotsname.  Keep the tail of an over-long path: the
		 *	basename is the half worth showing in a diagnostic.
		 */
		if (nl > MAXSTRLG) {
			nm += nl - MAXSTRLG;
			nl = MAXSTRLG;
		}

		ptoken(bufptr, IFILE);
		ptoken(bufptr, STRING);
		movestr((char *)&(((lgtype *)bufptr)[1]), nm, nl);
		bstrlg(bufptr, nl);

		ptoken(bufptr, ILINENO);
		ptoken(bufptr, INT);
		plong(bufptr, 1);
		newfflag = 0;
	}

	while (bufptr < bufub) {
	loop:
		switch (yylval = CHARTYPE(val = getchar())) {
		case SCANEOF:
			inbufptr = 0;
			goto endoffile;

		case NEEDSBUF:
			inbufptr = fillinbuffer();

			if (inbufptr == 0)
				goto endoffile;
			goto loop;

		case DIV:				/*process C style comments*/
			if ((val = getchar()) == '*') { /*comment prelude*/
				int incomment;

				linescrossed = 0;
				incomment = 1;
				val = getchar(); /*skip over the * */
				do {
					while ((val != '*') &&
					       (val != '\n') &&
					       (val != EOFCHAR) &&
					       (val != NEEDCHAR))
						val = getchar();

					if (val == '\n') {
						scanlineno++;
						linescrossed++;
					}
					else if (val == EOFCHAR)
						goto endoffile;

					if (val == NEEDCHAR) {
						inbufptr = fillinbuffer();

						if (inbufptr == 0)
							goto endoffile;
						lineno++;
						incomment = 1;
						val = getchar(); /*pull in the new char*/
					}
					else { /*its a star */
						val = getchar();
						incomment = val != '/';
					}
				}
				while (incomment);
				val = ILINESKIP;
				yylval = linescrossed;
				goto ret;
			}
			else { /*just an ordinary DIV*/
				ungetc(val);
				val = yylval = DIV;
				goto ret;
			}
		case SH:
			if (oval == NL) {
				/*
				 *	Attempt to recognize a C preprocessor
				 *	style comment '^#[ \t]*[0-9]*[ \t]*".*"
				 */
				val = getchar(); /*bump the #*/
				while (INCHARSET(val, SPACE))
					val = getchar(); /*bump white */
				if (INCHARSET(val, DIGIT)) {
					intval = 0;
					while (INCHARSET(val, DIGIT)) {
						intval = intval * 10 + val - '0';
						val = getchar();
					}
					while (INCHARSET(val, SPACE))
						val = getchar();

					if (val == '"') {
						ptoken(bufptr, ILINENO);
						ptoken(bufptr, INT);
						plong(bufptr, intval - 1);
						ptoken(bufptr, IFILE);
						/*
						 *	The '"' has already been
						 *	munched
						 *
						 *	eatstr will not eat
						 *	the trailing \n, so
						 *	it is given to the parser
						 *	and counted.
						 */
						goto eatstr;
					}
				}
			}

			/*
			 *	Well, its just an ordinary decadent comment
			 */
			while ((val != '\n') && (val != EOFCHAR))
				val = getchar();

			if (val == EOFCHAR)
				goto endoffile;
			val = yylval = oval = NL;
			scanlineno++;
			goto ret;

		case NL:
			scanlineno++;
			val = yylval;
			goto ret;

		case SP:
			oval = SP; /*invalidate ^# meta comments*/
			goto loop;

		case REGOP: /* % , could be used as modulo, or register*/
			val = getchar();

			if (INCHARSET(val, DIGIT)) {
				yylval = val - '0';

				if (val == '1') {
					if (INCHARSET((val = getchar()), REGDIGIT))
						yylval = 10 + val - '0';
					else
						ungetc(val);
				}

				/*
				 *	God only knows what the original author
				 *	wanted this undocumented feature to
				 *	do.
				 *		%5++ is really  r7
				 */
				while (INCHARSET((val = getchar()), SIGN)) {
					if (val == '+')
						yylval++;
					else
						yylval--;
				}

				ungetc(val);
				val = REG;
			}
			else {
				ungetc(val);
				val = REGOP;
			}

			goto ret;

		case ALPH:
			yylval = val;

			if (INCHARSET(val, SZSPECBEGIN)) {
				if ((val = getchar()) == '`' || val == '^') {
					yylval |= 0100; /*convert to lower*/
					if (yylval == 'b')
						yylval = 1;
					else if (yylval == 'w')
						yylval = 2;
					else if (yylval == 'l')
						yylval = 4;
					else
						yylval = d124;
					val = SIZESPEC;
					goto ret;
				}
				else {
					ungetc(val);
					val = yylval; /*restore first character*/
				}
			}

			cp = yytext;

			do {
				if (cp < &yytext[NCPS])
					*cp++ = val;
			}
			while (INCHARSET((val = getchar()), ALPHA | DIGIT));
			*cp = '\0';
			while (INCHARSET(val, SPACE))
				val = getchar();
			ungetc(val);
		doit:
			tag = (op = *lookup(1))->s_tag;

			if (tag && tag != LABELID) {
				/* mask the opcode byte unsigned (it is otherwise sign-
				 * extended, e.g. movl 0xd0 -> -48, which would pollute
				 * bit 8) then OR in the 0xFD-escape flag for G/H. */
				yylval = (((struct instab *)op)->i_opcode & 0xff) | ((((struct instab *)op)->s_pad[0] == (char)0xff) ? 0x200
										     : ((struct instab *)op)->s_pad[0]		     ? 0x100
																     : 0);
				val = op->s_tag;
				goto ret;
			}
			else {
				/*
				 *	Its a name... (Labels are subsets ofname)
				 */
				yylval = (long)op;
				val = NAME;
				goto ret;
			}

		case DIG:
			base = 10;
			cp = fltchr;
			intval = 0;

			if (val == '0') {
				val = getchar();

				if (val == 'b') {
					yylval = -1;
					val = BFINT;
					goto ret;
				}

				if (val == 'f') {
					/*
					 *	Well, it appears to be a local label
					 *	reference, but check to see if
					 *	the next character makes it a floating
					 *	point constant.
					 */
					forb = getchar();
					ungetc(forb);

					if (!(INCHARSET(forb, (DIGIT | SIGN | FLOATEXP | POINT)))) {
						yylval = 1;
						val = BFINT;
						goto ret;
					}
				}

				if (INCHARSET(val, HEXFLAG)) {
					base = 16;
				}
				else if (INCHARSET(val, FLOATFLAG)) {
					uint32_t dmsw, dlsw;

					while ((cp < &fltchr[63]) &&
					       INCHARSET(
						       (val = getchar()),
						       (DIGIT | SIGN | FLOATEXP | POINT)))
						*cp++ = val;
					if (cp == fltchr) {
						yylval = 1;
						val = BFINT;
						goto ret;
					}

					ungetc(val);
					*cp++ = '\0';
					/*
					 * Convert the decimal literal to VAX D_floating
					 * with NO host FP.  The conversion engine and the
					 * .float rounding are separate feature gates:
					 *
					 *  feat_float_engine  FLTENG_ATOFO  = 3BSD/32V libc
					 *      atofo.s reproduction; FLTENG_ATOF41 = 4.0/4.1
					 *      libc atof.s (also == 4.1c-4.3 natof.c bignum
					 *      for in-range constants -- verified byte-exact).
					 *  feat_float_chop    a .float takes the D result's
					 *      high longword unchanged (pre-4.0 chop) vs the
					 *      double->float cvtdf ROUND the 4.0+ as performs
					 *      (asparse.c: `float flocal = dvalue`).
					 */
					if (feat_float_engine == FLTENG_ATOFO)
						vfp_pack_d(vfp_atof(fltchr), &dmsw, &dlsw);
					else
						vax_atof41(fltchr, &dmsw, &dlsw);
					fltval.vaxflt.vf_dmsw = dmsw;
					fltval.vaxflt.vf_dlsw = dlsw;
					fltval.vaxflt.vf_single = feat_float_chop ? dmsw
										  : vfp_pack_f(vfp_unpack_d(dmsw, dlsw));
					val = FLTNUM;
					goto ret;
				}
				else {
					ungetc(val);
					base = 8;
				}
			}
			else {
				forb = getchar();

				if (forb == 'f' || forb == 'b') {
					yylval = val - '0' + 1;

					if (forb == 'b')
						yylval = -yylval;
					val = BFINT;
					goto ret;
				}

				ungetc(forb); /* put back non zero */
				goto middle;
			}
			while ((val = getchar()) == '0')
				continue;
			ungetc(val);
			while (INCHARSET((val = getchar()), DIGIT) ||
			       (base == 16 && (INCHARSET(val, HEXLDIGIT | HEXUDIGIT)))) {
				if (base == 8)
					intval <<= 3;
				else if (base == 10)
					intval *= 10;
				else {
					intval <<= 4;

					if (INCHARSET(val, HEXLDIGIT))
						val -= 'a' - 10 - '0';
					else if (INCHARSET(val, HEXUDIGIT))
						val -= 'A' - 10 - '0';
				}
			middle:
				val -= '0';

				/*
				 *	Bound the store the way the float path
				 *	above does.  This loop wrote one byte per
				 *	digit into fltchr[64] with no limit, so a
				 *	numeric literal of 64 or more digits --
				 *	`.long 111...' -- ran off the end of a
				 *	stack buffer.  intval still accumulates
				 *	every digit; only the copy kept for
				 *	get_quad is capped, and a number that long
				 *	has already overflowed the 64-bit value it
				 *	would have produced.
				 */
				if (cp < &fltchr[sizeof fltchr - 1])
					*cp++ = val;

				intval += val;
			}

			ungetc(val);
			*cp = 0;
			maxstrlg = cp - fltchr;

			if ((maxstrlg > 8) && (((base == 8) && ((maxstrlg > 11) || ((maxstrlg == 11) && (*fltchr > 3)))) || ((base == 16) && (maxstrlg > 8)) || ((base == 10) && (maxstrlg >= 10)))) {
				val = QUAD;
				get_quad(base, fltchr, cp, &quadval);
			}
			else
				val = INT;
			goto ret;

		case LSH:
		case RSH:
			/*
			 *	We allow the C style operators
			 *	<< and >>, as well as < and >
			 */
			if ((base = getchar()) != val)
				ungetc(base);
			val = yylval;
			goto ret;

		case MINUS:
			if ((val = getchar()) == '(')
				yylval = val = MP;
			else {
				ungetc(val);
				val = MINUS;
			}

			goto ret;

		case SQ:
			if ((yylval = getchar()) == '\n')
				scanlineno++; /*not entirely correct*/
			intval = yylval;
			val = INT;
			goto ret;

		case DQ:
		eatstr:
			linescrossed = 0;
			maxstrlg = (char *)bufub - (char *)bufptr;

			if (maxstrlg < MAXSTRLG) {
				ungetc('"');
				*(toktype *)bufptr = VOID;
				bufub = bufptr;
				goto done;
			}

			if (maxstrlg > MAXSTRLG)
				maxstrlg = MAXSTRLG;

			ptoken(bufptr, STRING);
			lgbackpatch = bufptr; /*this is where the size goes*/
			bufptr += sizeof(lgtype);
			/*
			 *	bufptr is now set to
			 *	be stuffed with characters from
			 *	the input
			 */

			/*
			 *	Stop at the buffer sentinels as well as at a string
			 *	escape.  EOFCHAR and NEEDCHAR are negative and so
			 *	belong to no character class; that used to be
			 *	answered by an out-of-bounds read of charsets[], and
			 *	once the class test started correctly saying "no" the
			 *	loop ran straight off the end of the input buffer
			 *	instead.  Two bytes -- a quote and a backslash at end
			 *	of file -- were enough.  The code below already
			 *	expects to be handed these.
			 */
			for (;;) {
				if (maxstrlg <= 0)
					break;

				val = getchar();

				/*
				 *	The buffer sentinels are negative and so
				 *	belong to no character class.  That used to
				 *	be answered by an out-of-bounds read of
				 *	charsets[]; once the class test correctly
				 *	said "no", this loop ran off the end of the
				 *	input buffer instead -- a quote followed by
				 *	a backslash at end of file, two bytes, was
				 *	enough.  Refill on NEEDCHAR the way the
				 *	embedded-newline case below does, and leave
				 *	EOFCHAR for the chain after the loop.
				 */
				if (val == NEEDCHAR) {
					char *refill = fillinbuffer();

					if (refill == 0) {
						val = EOFCHAR;
						break;
					}

					inbufptr = refill;
					continue;
				}

				if (val == EOFCHAR || INCHARSET(val, STRESCAPE))
					break;
			stuff:
				maxstrlg -= 1;
				pchar(bufptr, val);
			}

			if (maxstrlg <= 0) { /*enough characters to fill a string buffer*/
				ungetc('"'); /*will read it next*/
			}
			else if (val == '"')
				; /*done*/
			else if (val == EOFCHAR) {
				/*
				 *	Unterminated string at end of file.  Hand the
				 *	marker back so the scanner's main loop sees the
				 *	end; without this the chain fell through to the
				 *	backslash arm below, which read another
				 *	character past the buffer.
				 */
				ungetc(EOFCHAR);
			}
			else if (val == '\n') {
				yywarning("New line embedded in a string constant.");
				scanlineno++;
				linescrossed++;
				val = getchar();

				if (val == EOFCHAR) {
				do_eof:
					pchar(bufptr, '\n');
					ungetc(EOFCHAR);
				}
				else if (val == NEEDCHAR) {
					/*
					 *	fillinbuffer() returns 0 at end
					 *	of file.  Assigning that straight
					 *	to inbufptr and then falling into
					 *	do_eof left ungetc doing
					 *	*--inbufptr through a null
					 *	pointer, so an unterminated
					 *	string literal at the end of a
					 *	file killed the assembler.  Keep
					 *	the old pointer: do_eof pushes
					 *	the EOF marker back into the
					 *	buffer we are still inside.
					 */
					char *refill = fillinbuffer();

					if (refill == 0)
						goto do_eof;

					inbufptr = refill;
					val = '\n';
					goto stuff;
				}
				else { /* simple case */
					ungetc(val);
					val = '\n';
					goto stuff;
				}
			}
			else {
				val = getchar(); /*skip the '\\'*/

				/*
				 *	A backslash with nothing after it: keep the
				 *	backslash and hand the sentinel back, so the
				 *	loop above sees end of file rather than
				 *	reading on past the buffer.
				 */
				if (val == EOFCHAR || val == NEEDCHAR) {
					ungetc(val);
					val = '\\';
					goto stuff;
				}

				if (INCHARSET(val, BSESCAPE)) {
					switch (val) {
					case 'b':
						val = '\b';
						goto stuff;
					case 'f':
						val = '\f';
						goto stuff;
					case 'n':
						val = '\n';
						goto stuff;
					case 'r':
						val = '\r';
						goto stuff;
					case 't':
						val = '\t';
						goto stuff;
					}
				}

				if (!(INCHARSET(val, OCTDIGIT)))
					goto stuff;
				base = 0;
				intval = 0;
				while ((base < 3) && (INCHARSET(val, OCTDIGIT))) {
					base++;
					intval <<= 3;
					intval += val - '0';
					val = getchar();
				}

				ungetc(val);
				val = (char)intval;
				goto stuff;
			}

			/*
			 *	bufptr now points at the next free slot
			 */
			bstrfromto(lgbackpatch, bufptr);

			if (linescrossed) {
				val = ILINESKIP;
				yylval = linescrossed;
				goto ret;
			}
			else
				goto builtval;

		case BADCHAR:
			linescrossed = lineno;
			lineno = scanlineno;
			yyerror("Illegal character mapped: %d, char read:(octal) %o",
				(int)yylval, val);
			lineno = linescrossed;
			val = BADCHAR;
			goto ret;

		default:
			val = yylval;
			goto ret;
		} /*end of the switch*/

	/*
	 *	here with one token, so stuff it
	 */
	ret:
		oval = val;
		ptoken(bufptr, val);

		switch (val) {
		case ILINESKIP:
			pint(bufptr, yylval);
			break;
		case SIZESPEC:
			pchar(bufptr, yylval);
			break;
		case BFINT:
			plong(bufptr, yylval);
			break;
		case INT:
			plong(bufptr, intval);
			break;
		case QUAD:
			plong(bufptr, quadval.quad_low_long);
			plong(bufptr, quadval.quad_high_long);
			break;
		case FLTNUM:
			pint(bufptr, fltval.vaxflt.vf_single);
			pint(bufptr, fltval.vaxflt.vf_dmsw);
			pint(bufptr, fltval.vaxflt.vf_dlsw);
			break;
		case NAME:
			pptr(bufptr, (long)(struct symtab *)yylval);
			break;
		case REG:
			pchar(bufptr, yylval);
			break;
		case INST0:
		case INSTn:
			/* int, not char: keeps the opcode unsigned and
			 * preserves the 0xFD-escape (G/H) bit in 0x100 */
			pint(bufptr, yylval);
			break;
		case IJXXX:
			pint(bufptr, yylval); /* int, not char: unsigned opcode (see INSTn) */
			pptr(bufptr, (long)(struct symtab *)symalloc());
			break;
		case ISTAB:
		case ISTABSTR:
		case ISTABNONE:
		case ISTABDOT:
		case IALIGN:
			pptr(bufptr, (long)(struct symtab *)symalloc());
			break;
			/*
			 *	default:
			 */
		}

	builtval:;
	} /*end of the while to stuff the buffer*/
done:
	bufferbox->tok_count = (toktype *)bufptr - &(bufferbox->toks[0]);

	/*
	 *	This is a real kludge:
	 *
	 *	We put the last token in the buffer to be  a MINUS
	 *	symbol.  This last token will never be picked up
	 *	in the normal way, but can be looked at during
	 *	a peekahead look that the short circuit expression
	 *	evaluator uses to see if an expression is complicated.
	 *
	 *	Consider the following situation:
	 *
	 *	.word	45		+	47
	 *        buffer 1      |  buffer 0
	 *	the peekahead would want to look across the buffer,
	 *	but will look in the buffer end zone, see the minus, and
	 *	fail.
	 */
	ptoken(bufptr, MINUS);
	InBufPtr = inbufptr; /*copy this back*/
}

struct Quad _quadtemp;

void
get_quad(int radix, char *cp_start, char *cp_end, struct Quad *quadptr)
{
	register char *cp = cp_start;	    /* r11 */
	register struct Quad *qp = quadptr; /* r10 */
	register long temp;		    /* r9 */
#ifndef vax
	unsigned long lo, hi;
#endif

#ifdef vax
	asm("clrq (r10)");

	for (; cp < cp_end; cp++) {
		switch (radix) {
		case 8:
			asm("ashq $3, (r10), (r10)");
			break;
		case 16:
			asm("ashq $4, (r10), (r10)");
			break;
		case 10:
			asm("ashq	$1, (r10), __quadtemp");
			asm("ashq	$3, (r10), (r10)");
			asm("addl2	__quadtemp, (r10)");
			asm("adwc	__quadtemp+4, 4(r10)");
			break;
		}

		asm("cvtbl	(r11), r9");
		asm("addl2	r9, (r10)");
		asm("adwc	$0, 4(r10)");
	}

#else
	/*
	 * Portable equivalent of the VAX ashq/addl2/adwc sequence above:
	 * qp holds a 64-bit value as two 32-bit halves (low, high). Each
	 * iteration multiplies it by radix (via shifts, matching how the
	 * VAX code shifts rather than uses a hardware multiply) and adds
	 * in the next already-binary-valued digit from *cp.
	 */
	lo = 0;
	hi = 0;

	for (; cp < cp_end; cp++) {
		switch (radix) {
		case 8:
			hi = (hi << 3) | (lo >> 29);
			lo = lo << 3;
			break;
		case 16:
			hi = (hi << 4) | (lo >> 28);
			lo = lo << 4;
			break;
		case 10: {
			unsigned long olo = lo, ohi = hi;
			unsigned long lo2 = olo << 1;
			unsigned long hi2 = (ohi << 1) | (olo >> 31);
			unsigned long lo8 = olo << 3;
			unsigned long hi8 = (ohi << 3) | (olo >> 29);

			lo = lo8 + lo2;
			hi = hi8 + hi2 + (lo < lo8);
		} break;
		}

		temp = lo;
		lo = lo + (unsigned long)(unsigned char)*cp;
		hi = hi + (lo < (unsigned long)temp);
	}

	qp->quad_low_long = (long)lo;
	qp->quad_high_long = (long)hi;
#endif
}
