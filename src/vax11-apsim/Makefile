# vax11-apsim -- user-mode VAX-11 Unix (a.out) simulator (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -pthread -I. -I$(COMMON)
TARGET = $(BIN)/vax11-apsim

# apsim is several separately-compiled units sharing apsim.h.  apsim_core.c is
# the machine (memory/CPU/exec/FP/vector) and the only unit that uses the ISA
# tables; the rest are the kernel-side subsystems.
OBJS = apsim.o apsim_core.o apsim_signal.o apsim_lwp.o apsim_io.o \
       apsim_syscall.o apsim_call.o apsim_load.o
HDRS = apsim.h $(COMMON)/vaxisa.h $(COMMON)/vaxfp.h \
       $(COMMON)/instrs $(COMMON)/instrs.esc

all: $(TARGET)

$(TARGET): $(OBJS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ $(OBJS)

%.o: %.c $(HDRS)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(TARGET) $(OBJS)

.PHONY: all clean
