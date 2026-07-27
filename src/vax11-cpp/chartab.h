/*
 * chartab.h -- the character-table offset, defined once.
 *
 * The character tables are indexed by plain char.  Where char is signed the
 * index runs -128..127, so an access needs the table's midpoint rather than
 * its base, and COFF is that midpoint.
 *
 * It lives here because it was defined TWICE -- once in cpp.c and once in
 * yylex.c, which is compiled into cpy.c as a separate translation unit -- each
 * with its own copy of the same machine test.  cpp.c builds the tables and
 * yylex.c reads them, so the two disagreeing is not a style problem: it is one
 * file writing fastab[c+128] and the other reading fastab[c+0].  Changing the
 * constant in one place produced a preprocessor that lexed almost everything
 * and failed on `defined', with "Illegal character d in preprocessor if".
 *
 * The test is CHAR_MIN, not the machine macros.  The original asked whether the
 * target was a pdp11, vax, m68k or tahoe -- a fair question for a preprocessor
 * compiled on the machine it runs on, and the wrong one here.  This is a cross
 * tool: those macros describe the machine it compiles FOR, and say nothing
 * about the one it runs on.  CHAR_MIN asks about the host directly, which is
 * whose arithmetic actually indexes these arrays.
 */
#ifndef VAX11_CPP_CHARTAB_H
#define VAX11_CPP_CHARTAB_H

#include <limits.h>

#if CHAR_MIN < 0
#define COFF 128
#else
#define COFF 0
#endif

#endif /* VAX11_CPP_CHARTAB_H */
