# vax11-objcopy -- copy and convert VAX objects (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -I$(COMMON)
TARGET = $(BIN)/vax11-objcopy

DEPS = objcopy.c $(COMMON)/vaxobj.h $(COMMON)/vaxar.h $(COMMON)/vaxelfw.h $(COMMON)/vaxelfstrip.h

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ objcopy.c

check: $(TARGET)
	cd tests && ./run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
