# vax11-das -- full-binary VAX-11 disassembler (host tool)
include ../common/config.mk

# ar.h resolves from the host's system headers; a.out.h + vaxisa.h from common.
CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-das

DEPS = das.c $(COMMON)/vaxisa.h $(COMMON)/a.out.h \
       $(COMMON)/instrs $(COMMON)/instrs.esc

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ das.c

check: $(TARGET)
	@sh tests/run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
