# vax11-apsim -- user-mode VAX-11 Unix (a.out) simulator (host tool)
include ../common/config.mk

# apsim is modern C, unlike the vintage K&R as/das that share config.mk's
# COMPAT set (whose -Wno-* suppressions can hide real LP64 defects).  Its flags
# fall in two groups: those the correct program DEPENDS ON, and diagnostics.
#
# SEMANTIC -- REQUIRED for correct behaviour (these change the generated code):
#   -std=gnu17           the dialect apsim is written in -- mixed declarations,
#                        _Thread_local, _Noreturn, __VA_ARGS__, and (with the
#                        _GNU_SOURCE apsim.h sets) the POSIX.1-2008/BSD library
#                        surface it calls.  It will not compile as intended
#                        under a stricter/older standard.
#   -fwrapv              the interpreter relies on two's-complement wrap for
#                        signed overflow (VAX add/sub/mul and the V condition
#                        code); without it that is undefined behaviour a
#                        compiler may exploit.
#   -fno-strict-aliasing guest memory is read and written through pointers of
#                        different types; strict aliasing would make that UB.
#   -pthread             one host thread per guest LWP + the GIL: the reentrant
#                        threading environment (and libpthread on older libc).
# On the current GCC/glibc the binary happens to run correctly even without the
# three -f*/-pthread flags, but they are guarantees, not optional tuning: they
# turn behaviour the code depends on from UB into defined behaviour.  Do not
# remove them.
APSIM_SEMANTIC = -std=gnu17 -fwrapv -fno-strict-aliasing -pthread
#
# DIAGNOSTICS -- do NOT affect the generated program; they only catch bugs at
# compile time.  apsim builds warning-clean under all of them (no -Wno-*).
# Only implicit-function-declaration is fatal (an undeclared pointer-returning
# function truncated to int is a genuine LP64 hazard); the rest are non-fatal
# so newly-enabled warnings can serve as a cleanup queue.
APSIM_WARN = -Wall -Wextra -Wformat=2 -Wstrict-prototypes -Wmissing-prototypes \
             -Wshadow -Wcast-qual -Wpointer-arith \
             -Werror=implicit-function-declaration

# -fcommon is deliberately absent: apsim's globals are single-sourced, so it
# links -fno-common (the default); tentative-definition merging is not relied on.
CFLAGS = $(OPT) $(APSIM_SEMANTIC) $(APSIM_WARN) -I. -I$(COMMON)

# SANITIZERS -- `make SAN=1` instruments the build with AddressSanitizer +
# UBSan.  apsim's threat model promises resilience against malformed guest images
# and guest-controlled sizes; those boundaries (loader, decoder, syscall
# marshalling) are exactly what ASan/UBSan exercise.  Instrumentation changes the
# generated code, so it is opt-in and outside APSIM_SEMANTIC -- not for release.
# -fno-sanitize-recover makes UBSan abort (nonzero exit) on the first violation
# so a probe run under it fails loudly rather than logging and continuing.
ifeq ($(SAN),1)
CFLAGS += -fsanitize=address,undefined -fno-sanitize-recover=undefined \
          -fno-omit-frame-pointer -g
endif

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

# Build the simulator (and the assembler the probes are assembled with), then
# run the deterministic a.out regression suite.
check test: all
	$(MAKE) -C ../vax11-as
	cd tests && ./run.sh

# Same suite under ASan+UBSan, then restore a normal build so the tree is left
# in its default (un-sanitized) state.  Leak detection is off: apsim is a short-
# lived interpreter that intentionally never frees its global ISA tables / guest
# address space, so the value here is memory-corruption detection (heap overflow,
# use-after-free) on the hostile-input paths, not leak accounting.
check-san:
	$(MAKE) SAN=1 clean all
	$(MAKE) -C ../vax11-as
	cd tests && ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
	            UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ./run.sh
	$(MAKE) clean all

.PHONY: all clean check test check-san
