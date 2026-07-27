# vax11-pcc -- the last Berkeley Portable C Compiler, VAX pass (host tool)
include ../common/config.mk

all: $(BIN)/vax11-pcc

MIP = mip
VAX = vax
CFLAGS = $(OPT) $(COMPAT) -DONEPASS -I. -I$(VAX) -I$(MIP)
TARGET = $(BIN)/vax11-pcc

SRCS = $(MIP)/allo.c $(MIP)/common.c $(MIP)/match.c $(MIP)/optim.c \
       $(MIP)/pftn.c $(MIP)/reader.c $(MIP)/scan.c $(MIP)/trees.c \
       $(MIP)/xdefs.c \
       $(VAX)/code.c $(VAX)/local.c $(VAX)/local2.c $(VAX)/order.c \
       $(VAX)/rel.c $(VAX)/stab.c $(VAX)/table.c

# pcclocal.h and pcctokens are DERIVED, by grepping the PCC_ macros out of
# pcc.h and localdefs.h.  The token list is prepended to the grammar as %term
# declarations, which is why cgram.c cannot be built from cgram.y alone.
pcclocal.h: $(VAX)/localdefs.h pcc.h
	cat $(VAX)/localdefs.h pcc.h | \
	    egrep '^#[ 	]*(define[ 	][ 	]*PCC(F|T|TM|OM)?_|ifdef|ifndef|endif)' | \
	    sed -e 's/PCC[A-Z]*_//' > $@

pcctokens: $(VAX)/localdefs.h pcc.h
	cat $(VAX)/localdefs.h pcc.h | \
	    egrep '^#[ 	]*define[ 	][ 	]*PCC_' | \
	    sed -e 's/^#[ 	]*define[ 	][ 	]*PCC_/%term	/' > $@

cgram.c: $(MIP)/cgram.y pcctokens
	cat pcctokens $(MIP)/cgram.y > cgram.tmp.y
	$(YACC) -o $@ cgram.tmp.y
	rm -f cgram.tmp.y

$(TARGET): $(SRCS) cgram.c pcclocal.h
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ $(SRCS) cgram.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET) cgram.c pcclocal.h pcctokens cgram.tmp.y

.PHONY: all check clean
