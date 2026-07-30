# vax11-strip -- remove symbols and relocation from VAX objects (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-strip

DEPS = strip.c $(COMMON)/vaxobj.h $(COMMON)/vaxelfstrip.h

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ strip.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
