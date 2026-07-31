# vax11-libc -- a K&R C library for VAX UNIX, built by the vax11 cross tools.
#
# ONE universal library, not a build per era.  `common/gen' and `common/stdio'
# are the ABI-independent C (string, ctype, malloc, qsort, the stdio core);
# `common/sys' is the kernel boundary -- the syscall-number stubs plus the few
# routines whose ABI moved between releases, which are single functions that
# dispatch on __univ at run time; `common/csu' is the startup; and `include' is
# the matched header set.  The universe is chosen when a program is LINKED
# (vax11-ld --universe=NAME stamps __univ), not when the library is built, so
# the same libc.a serves every personality.  The sources are 32V's own libc --
# this pcc's native K&R dialect -- with 3BSD's additions folded in.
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

INC    = -Iinclude
PPF    = $(INC) -Dvax

OBJ    = build
LIB    = $(OBJ)/libc.a
CRT0   = $(OBJ)/crt0.o
STUBS  = $(OBJ)/stubs

# every universe apsim can host and the library must serve.  The pure syscall
# stubs are GENERATED for this set from the numbers table; a call whose number
# moved across it becomes one stub that dispatches on __univ.  Add a universe
# here and its numbers (and any mover's dispatch) fall out of the table.
UNIVERSES = 32v 3bsd bsd42 bsd43 openbsd netbsdaout netbsd15elf netbsd
# The universes check-all RUNS the suite under.  The generated stubs dispatch on
# __univ RANGES, so the set above (the distinct-numbering points) covers the
# whole continuum from one build -- and the test set is therefore broader: every
# universe apsim can host, which is what proves the one libc.a is universal.
CHECKUNIV = 32v 3bsd bsd40 bsd41 bsd42 bsd43 bsd43tahoe net1 bsd43reno net2 \
	    ultrix bsd44 sys3 svr2 v8 v9 v10 \
	    openbsd openbsdelf openbsd64 netbsdaout netbsd15elf netbsd
TABLE     = ../vax11-apsim/docs/syscalls/numbers.tsv
GENNAMES := $(shell python3 tools/mkstubs.py --list $(TABLE) $(UNIVERSES))
GENOBJS  := $(addprefix $(OBJ)/,$(addsuffix .o,$(GENNAMES)))

VPATH  = common/gen common/stdio common/sys common/csu

CSRC   = $(wildcard common/gen/*.c) $(wildcard common/stdio/*.c)
SSRC   = $(wildcard common/gen/*.s) $(wildcard common/stdio/*.s) \
	 $(wildcard common/sys/*.s)
OBJS   = $(addprefix $(OBJ)/,$(notdir $(CSRC:.c=.o)) $(notdir $(SSRC:.s=.o))) \
	 $(GENOBJS)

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

# the generated syscall stubs: mkstubs writes them all in one pass (a stamp
# stands in for the set), then each assembles like any other .s
$(STUBS)/stamp: tools/mkstubs.py $(TABLE) | $(OBJ)
	@mkdir -p $(STUBS)
	python3 tools/mkstubs.py $(TABLE) $(STUBS) $(UNIVERSES)
	@touch $@
$(addprefix $(STUBS)/,$(addsuffix .s,$(GENNAMES))): $(STUBS)/stamp
$(OBJ)/%.o: $(STUBS)/%.s $(STUBS)/stamp | $(OBJ)
	$(AS) -o $@ $<

$(LIB): $(OBJS)
	@rm -f $(LIB)
	$(AR) r -f bsd-portable $(LIB) $(OBJS)
	$(RANLIB) $(LIB)

# the startup reads the __univ flag ld stamps in; one crt0 for every universe
$(CRT0): common/csu/crt0.s | $(OBJ)
	$(AS) -o $@ $<

check: all
	@sh tests/run.sh 32v

# the SAME libc.a under every universe apsim can host -- the proof that one
# build serves the whole span, not just the generation set
check-all: all
	@for u in $(CHECKUNIV); do \
		echo "== $$u =="; \
		sh tests/run.sh $$u || exit 1; \
	done

clean:
	rm -rf build

.PHONY: all check check-all clean
