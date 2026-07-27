# vax11-c2 -- the VAX peephole optimizer, 4.3BSD-Quasijarus line (host tool)
include ../common/config.mk

all: $(BIN)/vax11-c2

# 1980 K&R C, kept that way for the same reason vax11-pcc is: this is the
# optimizer c2 WAS, and rewriting it is a different project from porting it.
# Two things had to change to build it as a HOST tool rather than a VAX one,
# and both are recorded at the point of change in c20.c:
#
#   copy() found its own argument count with nargs(), an assembly routine that
#   reads the count byte out of the VAX call frame.  All twelve call sites pass
#   one argument, so it now takes one by prototype.
#
#   xalloc() dereferenced currentb before initialising it, which is harmless
#   where page 0 is mapped and fatal where it is not.
#
# getline() was renamed nextline(): the name is POSIX's now and the two have
# different types.
KNR = -Wno-implicit-int -Wno-implicit-function-declaration \
      -Wno-int-conversion -Wno-return-type -Wno-parentheses \
      -Wno-deprecated-non-prototype -Wno-unused-value -Wno-misleading-indentation

CFLAGS = $(OPT) $(COMPAT) $(KNR) -I.
TARGET = $(BIN)/vax11-c2
SRCS = c20.c c21.c c22.c

$(TARGET): $(SRCS) c2.h instrs.c2
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

check: $(TARGET)
	@sh tests/run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
