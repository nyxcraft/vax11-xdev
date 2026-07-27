# vax11-cc -- the C compiler driver, CSRG final line (host tool)
include ../common/config.mk

all: $(BIN)/vax11-cc

# 1990 K&R C, kept that way for the same reason the other passes are.
KNR = -Wno-implicit-int -Wno-implicit-function-declaration \
      -Wno-int-conversion -Wno-return-type -Wno-parentheses \
      -Wno-deprecated-non-prototype -Wno-unused-value

CFLAGS = $(OPT) $(COMPAT) $(KNR) -I.
TARGET = $(BIN)/vax11-cc

$(TARGET): cc.c toolpath.h
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ cc.c

check: $(TARGET)
	@sh tests/run.sh

clean:
	rm -f $(TARGET)

.PHONY: all check clean
