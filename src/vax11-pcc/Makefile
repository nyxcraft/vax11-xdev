# vax11-pcc -- the last Berkeley Portable C Compiler, VAX pass (host tool)
include ../common/config.mk

all: $(BIN)/vax11-pcc

MIP = mip
VAX = vax
# This is 1990 K&R C and it stays that way: it is the compiler pcc WAS, and
# rewriting it into C99 is a different project from porting it.  So the K&R
# constructs a modern compiler rejects outright -- implicit int, implicit
# declarations, the pointer/int looseness -- are demoted to warnings here
# rather than fixed in 15,000 lines of source.  clang errors on them by
# default where gcc does not, which is why this list exists at all.
#
# -Wno-pointer-to-int-cast is deliberately NOT here: that warning found the
# LP64 symbol-table hash bug, and it is the one class that must stay loud.
KNR = -Wno-implicit-int -Wno-implicit-function-declaration \
      -Wno-int-conversion -Wno-return-type -Wno-parentheses \
      -Wno-deprecated-non-prototype -Wno-unused-value

CFLAGS = $(OPT) $(COMPAT) $(KNR) -DONEPASS -I. -I$(VAX) -I$(MIP)
TARGET = $(BIN)/vax11-pcc

SRCS = $(MIP)/allo.c $(MIP)/common.c $(MIP)/match.c $(MIP)/optim.c \
       $(MIP)/pftn.c $(MIP)/reader.c $(MIP)/scan.c $(MIP)/trees.c \
       $(MIP)/xdefs.c \
       $(VAX)/code.c $(VAX)/local.c $(VAX)/local2.c $(VAX)/order.c \
       $(VAX)/rel.c $(VAX)/stab.c $(VAX)/table.c

# pcclocal.h and pcctokens are DERIVED, by grepping the PCC_ macros out of
# pcc.h and localdefs.h.  The token list is prepended to the grammar as %token
# declarations, which is why cgram.c cannot be built from cgram.y alone.
pcclocal.h: $(VAX)/localdefs.h pcc.h
	cat $(VAX)/localdefs.h pcc.h | \
	    egrep '^#[ 	]*(define[ 	][ 	]*PCC(F|T|TM|OM)?_|ifdef|ifndef|endif)' | \
	    sed -e 's/PCC[A-Z]*_//' \
		-e 's/^\([ 	]*#[ 	]*\(endif\|else\)\)[ 	].*$$/\1/' > $@

# The PCC_ macros are not all tokens.  Some are header guards -- PCC_TOKENS and
# PCC_LOCALTOKENS -- and some are aliases sharing an op number with another
# name.  The 1990 yacc did not care: it emitted #defines, so a spurious %token
# or a duplicate code was harmless.  bison emits an ENUM, where a name that is
# also a macro is a syntax error, and it rejects duplicate codes outright.
#
# So declare only what the grammar actually references.  Everything dropped
# stays available to the C code as a macro through pcclocal.h; nothing is lost.
pcctokens: $(VAX)/localdefs.h pcc.h $(MIP)/cgram.y
	cat $(VAX)/localdefs.h pcc.h | \
	    egrep '^#[ 	]*define[ 	][ 	]*PCC_' | \
	    sed -e 's/^#[ 	]*define[ 	][ 	]*PCC_/%token	/' | \
	    awk 'NR==FNR { g = g $$0 "\n"; next } \
		 g ~ ("[^A-Za-z_]" $$2 "[^A-Za-z_]")' $(MIP)/cgram.y - > $@

# pcclocal.h defines every PCC op as a MACRO, and bison emits an ENUM for the
# same names -- an enumerator whose identifier is a macro is a syntax error.
# The 1990 yacc emitted matching #defines instead, so the duplication was
# invisible.  Undefining them just before the enum costs nothing: bison then
# defines each name to the same value it had, and only this file is affected.
pccundef.h: pcctokens
	awk '{ print "#undef", $$2 }' pcctokens > $@

cgram.c: $(MIP)/cgram.y pcctokens pccundef.h
	{ cat pcctokens; \
	  sed -e '/^%}/i\#include "pccundef.h"' $(MIP)/cgram.y; } > cgram.tmp.y
	$(YACC) -o $@ cgram.tmp.y
	rm -f cgram.tmp.y

OBJS = $(SRCS:.c=.o) cgram.o

# common.c is shared by pass1 and pass2 and picks its half with PASS1COMMON,
# which is why the original gave it a rule of its own.  Compiling everything in
# one cc invocation cannot express that.
mip/common.o: mip/common.c pcclocal.h
	$(CC) $(CFLAGS) -DPASS1COMMON -c -o $@ mip/common.c

%.o: %.c pcclocal.h
	$(CC) $(CFLAGS) -c -o $@ $<

cgram.o: cgram.c pcclocal.h
	$(CC) $(CFLAGS) -c -o $@ cgram.c

$(TARGET): $(OBJS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ $(OBJS)

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET) cgram.c pcclocal.h pcctokens cgram.tmp.y pccundef.h $(OBJS)

.PHONY: all check clean
