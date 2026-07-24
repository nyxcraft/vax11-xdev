# vax11-apsim -- user-mode VAX-11 Unix (a.out) simulator (host tool)
include ../common/config.mk

# apsim is modern C, unlike the vintage K&R as/das that share config.mk's
# COMPAT set.  Give it a strict, modern diagnostic profile instead of those
# suppressions -- the -Wno-* flags there can hide real LP64 defects:
#   * no -fcommon: apsim's globals are single-sourced, so it links -fno-common
#     (the default); tentative-definition merging is not relied on.
#   * -std=gnu17 -fwrapv -fno-strict-aliasing: the dialect + wrap/aliasing
#     semantics the interpreter depends on (kept from COMPAT).
#   * -Werror only on implicit-function-declaration -- a genuine LP64 hazard
#     (an undeclared pointer-returning function truncated to int).  Other
#     warnings stay non-fatal so they can serve as a cleanup queue.
#   * -Wno-misleading-indentation: the shared soft-float tables in
#     common/vaxfp.h are deliberately dense; apsim's own code has none.
CFLAGS = $(OPT) -std=gnu17 -fwrapv -fno-strict-aliasing \
         -Wall -Wextra -Wformat=2 -Wstrict-prototypes -Wmissing-prototypes \
         -Werror=implicit-function-declaration -Wno-misleading-indentation \
         -pthread -I. -I$(COMMON)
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
