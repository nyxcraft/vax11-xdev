/* Copyright (c) 1980 Regents of the University of California */
/* "@(#)asscan.h 4.3 8/15/80" */
/*
 *	The character scanner is called to fill up one token buffer
 *
 *	However, once the tokens are filled up by the
 *	character scanner, they are used in both the first and the second
 *	pass.  Holes created by .stab removal are replaced
 *	with 'skip' tokens that direct the second pass to ignore the
 *	following tokens.
 */

#ifndef ASSCAN_H
#define ASSCAN_H

#define TOKBUFLG BUFSIZ

#define MAXVAX 32
#define SAFETY 16

#define AVAILTOKS TOKBUFLG -                            \
			  sizeof(int) -                 \
			  sizeof(struct tokbufdesc *) - \
			  MAXVAX - SAFETY

struct tokbufdesc {
	int tok_count; /*absolute byte length*/
	struct tokbufdesc *tok_next;
	char toks[AVAILTOKS];
	char bufovf[MAXVAX + SAFETY];
};

/*
 *	Definitions for handling tokens in the intermediate file
 *	buffers.
 *
 *	We want to have the compiler produce the efficient auto increment
 *	instruction for stepping through the buffer of tokens.  We must
 *	fool the type checker into thinking that a pointer can point
 *	to various size things.
 */

typedef char toktype;

typedef char *ptrall; /*all uses will be type cast*/
typedef short lgtype; /*for storing length of strings or skiping*/
/*
 *	defintions for putting various typed values
 *	into the intermediate buffers
 *	ptr will ALWAYS be of type ptrall
 */

#define pchar(ptr, val) *ptr++ = val
#define puchar(ptr, val) *ptr++ = val

#define pshort(ptr, val) *(short *)ptr = val, ptr += sizeof(short)
#define pushort(ptr, val) *(unsigned short *)ptr = val, ptr += sizeof(short)
#define pint(ptr, val) *(int *)ptr = val, ptr += sizeof(int)
#define puint(ptr, val) *(unsigned int *)ptr = val, ptr += sizeof(int)
#define plong(ptr, val) *(long *)ptr = val, ptr += sizeof(long)
#define pulong(ptr, val) *(unsigned long *)ptr = val, ptr += sizeof(long)
#define pfloat(ptr, val) *(float *)ptr = val, ptr += sizeof(float)
#define pdouble(ptr, val) *(double *)ptr = val, ptr += sizeof(double)
#define pptr(ptr, val) *(long *)ptr = (val), ptr += sizeof(ptrall)
#define ptoken(ptr, val) *ptr++ = val
#define pstrlg(ptr, val) *(lgtype *)ptr = val, ptr += sizeof(short)
#define pskiplg(ptr, val) *(lgtype *)ptr = val, ptr += sizeof(short)

#define gchar(val, ptr) val = *ptr++
#define guchar(val, ptr) val = *ptr++

#define gshort(val, ptr) val = *(short *)ptr, ptr += sizeof(short)
#define gushort(val, ptr) val = *(unsigned short *)ptr, ptr += sizeof(short)
#define gint(val, ptr) val = *(int *)ptr, ptr += sizeof(int)
#define guint(val, ptr) val = *(unsigend int *)ptr, ptr += sizeof(int)
#define glong(val, ptr) val = *(long *)ptr, ptr += sizeof(long)
#define gulong(val, ptr) val = *(unsigned long *)ptr, ptr += sizeof(long)
#define gfloat(val, ptr) val = *(float *)ptr, ptr += sizeof(float)
#define gdouble(val, ptr) val = *(double *)ptr, ptr += sizeof(double)
#define gptr(val, ptr) val = *(long *)ptr, ptr += sizeof(ptrall)
#define gtoken(val, ptr) val = *ptr++
#define gstrlg(val, ptr) val = *(lgtype *)ptr, ptr += sizeof(short)
#define gskiplg(val, ptr) val = *(lgtype *)ptr, ptr += sizeof(short)

extern ptrall tokptr; /*the next token to consume, call by copy*/
extern ptrall tokub;  /*current upper bound in the current buffer*/

/*
 *	Strings are known for their characters and for their length.
 *	We cannot use a normal zero termination byte, because strings
 *	can contain anything.
 *
 *	We have two "strings", so that an input string that is too long can be
 *	split across two string buffers, and not confuse the yacc grammar.
 *	(This is probably superflous)
 *
 *	We have a third string of nulls so that the .skip can be
 *	handled in the same way as strings.
 */
#define MAXSTRLG 127

/*
 *	str_lg is lgtype (not char) because that is the width the scanner
 *	actually writes into the token stream -- see bstrlg/pstrlg above.
 *	Reading it back into a signed char turned a length of 131 into -125,
 *	and the parser then wrote its NUL terminator 125 bytes BEFORE the
 *	destination array; that is what corrupted the assembly of any file
 *	whose pathname ran past about 128 characters.
 *
 *	str has one byte more than the longest string the scanner will emit,
 *	because two consumers (the .file and .stabs cases in asparse.c) write
 *	str[str_lg] = '\0' -- at str_lg == MAXSTRLG that landed one past the
 *	end, on the next strdesc's length field.
 */
struct strdesc {
	lgtype str_lg;
	char str[MAXSTRLG + 1];
};

extern struct strdesc strbuf[3];
extern struct strdesc *strptr; /*points to the current string*/
extern int strno;	       /*the current string being filled*/

/*
 *	The scanner's entry points.  These need the ptrall / toktype /
 *	struct tokbufdesc definitions above, so they cannot live in as.h.
 */
void buildskip(ptrall from, ptrall to);
void closetmpfile(void);
char *fillinbuffer(void);
void get_quad(int radix, char *cp_start, char *cp_end, struct Quad *quadptr);
void inittmpfile(void);
void movestr(char *to, char *from, int lg);
void new_dot_s(char *namep);
void scan_dot_s(struct tokbufdesc *bufferbox);
toktype yylex(void);

#endif /* ASSCAN_H */
