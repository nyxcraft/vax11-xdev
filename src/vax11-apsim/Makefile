# vax11-apsim -- user-mode VAX-11 Unix (a.out) simulator (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -pthread -I. -I$(COMMON)
TARGET = $(BIN)/vax11-apsim

# apsim.c is one translation unit that #includes the module fragments below.
DEPS = apsim.c apsim_mem.h apsim_cpu.h apsim_signal.h apsim_lwp.h apsim_io.h \
       apsim_syscall.h apsim_call.h apsim_fp.h apsim_vector.h apsim_load.h \
       apsim_exec.h $(COMMON)/vaxisa.h $(COMMON)/vaxfp.h \
       $(COMMON)/instrs $(COMMON)/instrs.esc

all: $(TARGET)

$(TARGET): $(DEPS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ apsim.c

clean:
	rm -f $(TARGET)

.PHONY: all clean
