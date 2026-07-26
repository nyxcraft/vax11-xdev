# vax11-addr2line -- addresses to functions and source lines (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-addr2line

DEPS = addr2line.c $(COMMON)/vaxobj.h $(COMMON)/vaxar.h

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ addr2line.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
