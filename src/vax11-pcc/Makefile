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

# pcclocal.h is DERIVED, by grepping the PCC_ op macros out of pcc.h and
# localdefs.h with their prefix stripped; every .c file needs it at compile.
pcclocal.h: $(VAX)/localdefs.h pcc.h
	cat $(VAX)/localdefs.h pcc.h | \
	    egrep '^#[ 	]*(define[ 	][ 	]*PCC(F|T|TM|OM)?_|ifdef|ifndef|endif)' | \
	    sed -e 's/PCC[A-Z]*_//' \
		-e 's/^\([ 	]*#[ 	]*\(endif\|else\)\)[ 	].*$$/\1/' > $@

# cgram.c is the COMMITTED parser, generated from mip/cgram.y by a PERIOD BSD
# yacc run under vax11-apsim -- the Johnson yacc pcc was actually built with,
# not the host bison.  cgram.y has no yacc `include', so the grammar's terminals
# are prepended as %token lines from pcctokens (below).  The period yacc emits
# #defines for them, matching pcclocal.h's macros exactly, so nothing else is
# needed.  (bison instead emits an enum, whose identifiers collide with those
# macros -- which is why an earlier port carried a pccundef.h to #undef them
# first; with the real yacc that workaround is gone.)
#
# To regenerate after editing mip/cgram.y or the token set (needs a BSD yacc
# a.out and its yaccpar; ROOT is a 4.xBSD tree):
#   make pcctokens
#   cat pcctokens mip/cgram.y > cgram.tmp.y
#   VAX11_UNIVERSE=bsd43 APSIM_ROOT=$(ROOT) \
#       $(BIN)/vax11-apsim $(ROOT)/usr/bin/yacc cgram.tmp.y
#   mv y.tab.c cgram.c && rm cgram.tmp.y
#
# pcctokens: the PCC_ op macros the grammar actually references, as %token
# lines carrying their op numbers.  (The PCC_ set also holds header guards and
# aliases; declaring only the referenced ones keeps the token table clean.)
pcctokens: $(VAX)/localdefs.h pcc.h $(MIP)/cgram.y
	cat $(VAX)/localdefs.h pcc.h | \
	    egrep '^#[ 	]*define[ 	][ 	]*PCC_' | \
	    sed -e 's/^#[ 	]*define[ 	][ 	]*PCC_/%token	/' | \
	    awk 'NR==FNR { g = g $$0 "\n"; next } \
		 g ~ ("[^A-Za-z_]" $$2 "[^A-Za-z_]")' $(MIP)/cgram.y - > $@

# Never regenerate cgram.c from a .y with the host yacc: it is committed
# period-yacc output (see above).
%.c: %.y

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

# cgram.c is committed (period-yacc output), not a build artifact -- keep it.
clean:
	rm -f $(TARGET) pcclocal.h pcctokens cgram.tmp.y $(OBJS)

.PHONY: all check clean
