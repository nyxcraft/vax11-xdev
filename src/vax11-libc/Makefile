# vax11-libc -- a K&R C library for VAX UNIX, built by the vax11 cross tools.
#
# One source tree, selected per UNIVERSE at build time.  `common' is the
# ABI-independent C library (string, ctype, malloc, qsort, the stdio core);
# `abi/<universe>' is the kernel boundary -- syscall stubs, cerror, sbrk,
# setjmp -- and `include' is the matched header set.  The 32V universe is
# vendored from 32V's own libc, which is this pcc's native K&R dialect.
#
# The tools are the cross toolchain in ../../bin, not the host cc: this builds
# VAX objects.  A `.s' is assembled directly -- vax11-as reads a `#' comment as
# a comment -- and only falls back to cpp for the files that use cpp macros
# (doprnt names its registers with #define, the way 32V's own build does).

BIN    = ../../bin
CPP    = $(BIN)/vax11-cpp
PCC    = $(BIN)/vax11-pcc
AS     = $(BIN)/vax11-as
AR     = $(BIN)/vax11-ar
RANLIB = $(BIN)/vax11-ranlib

UNIV   = 32v
INC    = -Iinclude
PPF    = $(INC) -Dvax

OBJ    = build/$(UNIV)
LIB    = $(OBJ)/libc.a
CRT0   = $(OBJ)/crt0.o

VPATH  = common/gen common/stdio common/sys abi/$(UNIV)/sys abi/$(UNIV)/csu

CSRC   = $(wildcard common/gen/*.c) $(wildcard common/stdio/*.c)
SSRC   = $(wildcard common/gen/*.s) $(wildcard common/stdio/*.s) \
	 $(wildcard common/sys/*.s) $(wildcard abi/$(UNIV)/sys/*.s)
OBJS   = $(addprefix $(OBJ)/,$(notdir $(CSRC:.c=.o)) $(notdir $(SSRC:.s=.o)))

all: $(LIB) $(CRT0)

$(OBJ):
	@mkdir -p $(OBJ)

# C -> preprocess, compile, assemble
$(OBJ)/%.o: %.c | $(OBJ)
	$(CPP) $(PPF) $< 2>/dev/null | $(PCC) 2>/dev/null | $(AS) -o $@

# assembly -> straight to as; fall back to cpp for the macro-using ones
$(OBJ)/%.o: %.s | $(OBJ)
	@$(AS) -o $@ $< 2>/dev/null \
	  || $(CPP) $(PPF) $< 2>/dev/null | $(AS) -o $@

$(LIB): $(OBJS)
	@rm -f $(LIB)
	$(AR) r -f bsd-portable $(LIB) $(OBJS)
	$(RANLIB) $(LIB)

# one crt0 for every universe; it reads the __univ flag ld stamps in
$(CRT0): common/csu/crt0.s | $(OBJ)
	$(AS) -o $@ $<

check: all
	@sh tests/run.sh $(UNIV)

# every universe that has an abi/<name>; build and test each
UNIVERSES = 32v 3bsd

check-all:
	@for u in $(UNIVERSES); do \
		echo "== $$u =="; \
		$(MAKE) --no-print-directory check UNIV=$$u || exit 1; \
	done

clean:
	rm -rf build

.PHONY: all check check-all clean
