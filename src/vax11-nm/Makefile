# vax11-nm -- symbols from VAX objects and archives (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-nm

DEPS = nm.c $(COMMON)/vaxobj.h $(COMMON)/vaxar.h

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ nm.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
