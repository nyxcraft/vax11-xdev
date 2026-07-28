# vax11-ld -- link VAX a.out objects (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-ld

DEPS = ld.c $(COMMON)/vaxobj.h $(COMMON)/vaxar.h $(COMMON)/universe.h

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ ld.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
