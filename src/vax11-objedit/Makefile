# vax11-objedit -- edit object header fields in place (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-objedit

DEPS = objedit.c $(COMMON)/vaxobj.h $(COMMON)/vaxar.h

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ objedit.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
