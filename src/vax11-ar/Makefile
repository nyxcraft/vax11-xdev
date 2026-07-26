# vax11-ar -- multi-personality VAX UNIX archive tool (host tool)
include ../common/config.mk

# vaxar.h lives in common because ranlib and ld will read the same formats.
CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-ar

DEPS = ar.c $(COMMON)/vaxar.h

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ ar.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
