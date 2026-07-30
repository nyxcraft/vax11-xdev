# vax11-tsort -- topological sort, the companion to vax11-lorder (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT)
TARGET = $(BIN)/vax11-tsort
DEPS = tsort.c

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ tsort.c

check: $(TARGET)
	@sh tests/run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
