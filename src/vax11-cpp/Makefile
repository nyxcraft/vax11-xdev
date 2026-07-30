# vax11-cpp -- the Reiser C preprocessor, as pcc used it (host tool)
include ../common/config.mk

# VAX11_INCLUDE is where the target's headers live.  It is NOT the host's
# /usr/include: preprocessing VAX source against the build machine's headers
# picks up the wrong word sizes and struct layouts, and does it silently.
VAX11_INCLUDE ?= /usr/local/lib/vax11/include

CFLAGS = $(OPT) $(COMPAT) -Dunix=1 -DFLEXNAMES -DMACHINE='"vax"' \
	 -DVAX11_INCLUDE='"$(VAX11_INCLUDE)"' -I.
TARGET = $(BIN)/vax11-cpp

all: $(TARGET)

# Cancel make's built-in ".y -> .c via yacc" rule: cpy.c is committed and must
# not be silently regenerated with the host yacc (bison).  Regeneration is the
# documented apsim command below, run by hand.
%.c: %.y

# cpy.c is the committed #if-expression parser, generated from cpy.y by a
# PERIOD BSD yacc run under vax11-apsim -- the authentic Johnson yacc, not
# whatever the host calls `yacc' (usually GNU bison, whose ten-times-larger
# output is a different program).  yylex.c is #included by the grammar's tail,
# so it is a compile dependency of cpy.c rather than a separate object.
#
# To regenerate after editing cpy.y (needs a BSD yacc a.out and its yaccpar;
# ROOT is a 4.xBSD tree):
#   VAX11_UNIVERSE=bsd43 APSIM_ROOT=$(ROOT) \
#       $(BIN)/vax11-apsim $(ROOT)/usr/bin/yacc cpy.y && mv y.tab.c cpy.c
$(TARGET): cpp.c cpy.c yylex.c chartab.h pathnames.h
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ cpp.c cpy.c

check: $(TARGET)
	cd tests && ./run.sh

# cpy.c is a committed source, not a build artifact -- do not delete it.
clean:
	rm -f $(TARGET)

.PHONY: all check clean
