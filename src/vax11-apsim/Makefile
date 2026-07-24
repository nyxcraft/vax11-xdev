# vax11-apsim -- user-mode VAX-11 Unix (a.out) simulator (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -pthread -I. -I$(COMMON)
TARGET = $(BIN)/vax11-apsim

DEPS = apsim.c apsim_exec.h $(COMMON)/vaxisa.h $(COMMON)/vaxfp.h \
       $(COMMON)/instrs $(COMMON)/instrs.esc

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ apsim.c

clean:
	rm -f $(TARGET)

.PHONY: all clean
