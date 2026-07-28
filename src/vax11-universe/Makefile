# vax11-universe -- coordinated tool and simulator personality environment
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT)
TARGET = $(BIN)/vax11-universe

all: $(TARGET)

$(TARGET): universe.c
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ universe.c

check: $(TARGET)
	@sh tests/run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
