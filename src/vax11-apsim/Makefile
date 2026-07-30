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

# `make SAN=thread` instruments with ThreadSanitizer instead.  A separate mode
# because TSan and ASan cannot coexist, and because it targets a different
# claim: not "malformed input cannot corrupt memory" but "the GIL actually
# serializes what it says it serializes".  That is the part of apsim with the
# most room for a quiet bug -- one host thread per guest LWP, the lock dropped
# around every blocking syscall, an async signal catcher, and per-LWP state
# that has already been wrong once (see the memory-fault flags, and the tty
# stop-signal mirror).
ifeq ($(SAN),thread)
CFLAGS += -fsanitize=thread -fno-omit-frame-pointer -g
endif

TARGET = $(BIN)/vax11-apsim

# apsim is several separately-compiled units sharing apsim.h.  apsim_core.c is
# the machine (memory/CPU/exec/FP/vector) and the only unit that uses the ISA
# tables; the rest are the kernel-side subsystems.
OBJS = apsim.o apsim_core.o apsim_signal.o apsim_lwp.o apsim_io.o \
       apsim_syscall.o apsim_call.o apsim_load.o apsim_loadparse.o
HDRS = apsim.h apsim_loadparse.h $(COMMON)/universe.h $(COMMON)/vaxisa.h $(COMMON)/vaxfp.h \
       $(COMMON)/instrs $(COMMON)/instrs.esc

# do_syscall()'s switch is split into topical #included fragments (see the head
# of apsim_syscall.c); a fragment edit must rebuild that object.
SYSINC = $(wildcard apsim_sys_*.inc)

all: $(TARGET)

$(TARGET): $(OBJS)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ $(OBJS)

%.o: %.c $(HDRS)
	$(CC) $(CFLAGS) -c $< -o $@

apsim_syscall.o: $(SYSINC)

clean:
	rm -f $(TARGET) $(OBJS)
	rm -rf $(FUZZ)/corpus $(FUZZ)/mkseeds $(FUZZ)/fuzz_load $(FUZZ)/fuzz_smoke \
	       $(FUZZ)/fuzz_vaxfp $(FUZZ)/fuzz_vaxfp_smoke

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
	$(MAKE) fuzz-smoke
	$(MAKE) fuzz-fp-smoke
	$(MAKE) clean all

# The same suite under ThreadSanitizer.  Run through `setarch -R`: TSan needs a
# predictable address space and refuses to start under this host's ASLR entropy
# with "unexpected memory mapping".  Disabling randomization for the run is the
# standard remedy and costs nothing here -- apsim's own behaviour does not
# depend on layout.  The personality is inherited, so wrapping the harness once
# covers every apsim it spawns.
# Reports go to log_path rather than stderr because the harness discards stderr
# for most probes -- a race would otherwise show only as an unexplained "FAIL
# (rc=66)", 66 being TSan's own exit code.  One file per apsim process, and the
# files exist only when there is something in them, so the summary below is
# empty exactly when the run was clean.
TSANLOG = tests/tsan.log
check-tsan:
	$(MAKE) SAN=thread clean all
	$(MAKE) -C ../vax11-as
	rm -f $(TSANLOG).*
	-cd tests && setarch -R env \
	    TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1:log_path=tsan.log \
	    ./run.sh
	@if ls $(TSANLOG).* >/dev/null 2>&1; then \
	    echo "--- ThreadSanitizer findings ---"; \
	    grep -h '^SUMMARY: ThreadSanitizer' $(TSANLOG).* | sed 's/ (BuildId.*//' | sort -u; \
	    echo "(full reports in $(TSANLOG).*)"; exit 1; \
	else echo "ThreadSanitizer: clean"; fi
	$(MAKE) clean all

# ---- loader fuzzing (image parsers -- apsim's top hostile-input boundary) ----
FUZZ         = tests/fuzz
FUZZCC      ?= clang
FUZZ_SECONDS ?= 60

# Seed corpus of valid images (a.out + ELF), generated by a plain-cc build of
# mkseeds, which self-checks each seed against the parser.
$(FUZZ)/corpus/.stamp: $(FUZZ)/mkseeds.c apsim_loadparse.c apsim_loadparse.h
	mkdir -p $(FUZZ)/corpus
	$(CC) -I. -o $(FUZZ)/mkseeds $(FUZZ)/mkseeds.c apsim_loadparse.c
	$(FUZZ)/mkseeds $(FUZZ)/corpus
	touch $@

# Coverage-guided fuzzing (needs clang + libFuzzer).  `make fuzz FUZZ_SECONDS=0`
# runs until Ctrl-C; findings land as $(FUZZ)/crash-* (curate real ones into the
# corpus as permanent regression seeds).
fuzz: $(FUZZ)/fuzz_load.c apsim_loadparse.c apsim_loadparse.h $(FUZZ)/corpus/.stamp
	$(FUZZCC) -g -O1 -I. -fsanitize=fuzzer,address,undefined \
	    $(FUZZ)/fuzz_load.c apsim_loadparse.c -o $(FUZZ)/fuzz_load
	cd $(FUZZ) && ./fuzz_load -max_total_time=$(FUZZ_SECONDS) -print_final_stats=1 corpus

# Deterministic corpus replay under ASan+UBSan -- a fast smoke test that needs no
# libFuzzer, so it fits the standard sanitizer flow (run from check-san).
fuzz-smoke: $(FUZZ)/fuzz_load.c apsim_loadparse.c apsim_loadparse.h $(FUZZ)/corpus/.stamp
	$(CC) -g -O1 -I. -fsanitize=address,undefined -DSTANDALONE \
	    $(FUZZ)/fuzz_load.c apsim_loadparse.c -o $(FUZZ)/fuzz_smoke
	$(FUZZ)/fuzz_smoke $(FUZZ)/corpus/*

# ---- softfloat fuzzing (the other dependency-free unit) ----
# common/vaxfp.h is pure functions over integers with no state, so the fuzzer
# drives exactly the code the simulator runs.  There is no reference to diff
# against -- writing the softfloat is what removed the reference -- so the
# target asserts PROPERTIES: round trips, commutativity, identities, compare
# antisymmetry, and that ordinary arithmetic never invents a reserved operand.
fuzz-fp: $(FUZZ)/fuzz_vaxfp.c $(COMMON)/vaxfp.h
	$(FUZZCC) -g -O1 -I. -I$(COMMON) -fsanitize=fuzzer,address,undefined \
	    -fno-sanitize-recover=undefined $(FUZZ)/fuzz_vaxfp.c -o $(FUZZ)/fuzz_vaxfp
	cd $(FUZZ) && ./fuzz_vaxfp -max_total_time=$(FUZZ_SECONDS) -print_final_stats=1

# No corpus: with no arguments the target sweeps a deterministic lattice of
# exponents against a set of fractions, which covers the F format's interesting
# encodings more evenly than a saved corpus would and needs nothing on disk.
fuzz-fp-smoke: $(FUZZ)/fuzz_vaxfp.c $(COMMON)/vaxfp.h
	$(CC) -g -O1 -I. -I$(COMMON) -fsanitize=address,undefined \
	    -fno-sanitize-recover=undefined -DSTANDALONE \
	    $(FUZZ)/fuzz_vaxfp.c -o $(FUZZ)/fuzz_vaxfp_smoke
	$(FUZZ)/fuzz_vaxfp_smoke

.PHONY: all clean check test check-san check-tsan fuzz fuzz-smoke fuzz-fp fuzz-fp-smoke
