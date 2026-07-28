# vax11-lorder -- object dependency pairs for tsort(1)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-lorder
DEPS = lorder.c $(COMMON)/vaxobj.h $(COMMON)/vaxar.h

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ lorder.c

check: $(TARGET)
	@sh tests/run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
