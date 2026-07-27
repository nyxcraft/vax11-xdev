/* Copyright (c) 1980 Regents of the University of California */
/* "@(#)asexpr.h 4.2 8/15/80" */
/*
 *	Definitions to parse tokens
 */

#ifndef ASEXPR_H
#define ASEXPR_H

#define ERROR(string)    \
	yyerror(string); \
	goto errorfix

#define peekahead (*tokptr)

#define shift val = yylex()
#define advance shift

#define shiftover(token)                   \
	if (val != token) {                \
		yyerror("token expected"); \
		goto errorfix;             \
	}                                  \
	shift

#define advanceover shiftover

/*
 *	To speed up the expression processing, we class the input tokens
 *	into various sets.
 *
 *	We don't call the recursive descent expression analyzer if we can
 *	determine by looking at the next token after the first token in
 *	an expression that the expression is simple (name, integer or floating
 *	point value).  Expressions with operators are parsed using the recursive
 *	descent method.
 */

/*
 *	Functional forwards for expression utility routines
 */
struct exp *combine(int op, struct exp *exp1, struct exp *exp2);
struct exp *boolterm(void);
struct exp *term(void);
struct exp *factor(void);
struct exp *yukkyexpr(int val, long np);
int exprparse(int inval, struct exp **backexpr);

/*
 *	The set definitions
 */

extern char tokensets[(LASTTOKEN) - (FIRSTTOKEN) + 1];

#define LINSTBEGIN 01	/*SEMI, NL, NAME*/
#define EBEGOPS 02	/*LP, MINUS, TILDE*/
#define YUKKYEXPRBEG 04 /*NAME, INSTn, INST0, REG, BFINT*/
#define SAFEEXPRBEG 010 /*INT, FLTNUM*/
#define ADDOPS 020	/*PLUS, MINUS*/
#define BOOLOPS 040	/*IOR, XOR, AND*/
#define MULOPS 0100	/*LSH, RSH, MUL, DIV, TILDE*/

#define INTOKSET(val, set) (tokensets[(val)] & (set))

/*
 *	The fast path skips the recursive-descent parser for a lone name or
 *	number.  Its `xp = (struct exp *)yylval' arm is only meaningful when
 *	the token really is one of those: for anything else yylval holds the
 *	token code itself, and casting that to a pointer handed every caller a
 *	wild struct exp * to dereference.  `.byte 0,' -- a trailing comma --
 *	was enough to segfault the assembler that way.  Requiring an
 *	expression-start token here sends everything else down the else arm,
 *	where factor() reports "Bad expression syntax" and yields a real
 *	expression slot.  Valid input cannot tell the difference: an
 *	expression always starts with one of these token classes.
 */
#define expr(xp, val)                                                                                 \
	{                                                                                             \
		if (INTOKSET(val, YUKKYEXPRBEG + SAFEEXPRBEG) &&                                      \
		    (!INTOKSET(val, EBEGOPS)) && (!INTOKSET(peekahead, ADDOPS + BOOLOPS + MULOPS))) { \
			if (INTOKSET(val, YUKKYEXPRBEG))                                              \
				xp = yukkyexpr(val, yylval);                                          \
			else                                                                          \
				xp = (struct exp *)yylval;                                            \
			shift;                                                                        \
		}                                                                                     \
		else {                                                                                \
			val = exprparse(val, ptrloc1xp);                                              \
			xp = loc1xp;                                                                  \
		}                                                                                     \
	}

/*
 *	Registers can be either of the form r0...pc, or
 *	of the form % <expression>
 *	NOTE:	Reizers documentation on the assembler says that it
 *	can be of the form r0 + <expression>.. That's not true.
 *
 *	NOTE:	Reizer's yacc grammar would seem to allow an expression
 *	to be: (This is undocumented)
 *		a)	a register
 *		b)	an Instruction (INSTn or INST0)
 */

#define findreg(regno)                         \
	if (val == REG) {                      \
		regno = yylval;                \
		shift;                         \
	}                                      \
	else if (val == REGOP) {               \
		shift; /*over the REGOP*/      \
		val = funnyreg(val, ptrregno); \
	}                                      \
	else {                                 \
		ERROR("register expected");    \
	}

#endif /* ASEXPR_H */
