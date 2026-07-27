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

# cpy.y is the #if expression parser; yylex.c is #included by it, not compiled
# separately, which is why it is a dependency and not a source.
cpy.c: cpy.y yylex.c
	$(YACC) -o $@ cpy.y

$(TARGET): cpp.c cpy.c pathnames.h
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ cpp.c cpy.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET) cpy.c

.PHONY: all check clean
