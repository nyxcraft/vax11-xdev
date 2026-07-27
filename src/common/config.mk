# Shared build configuration for the VAX-11 host tools (as / das / apsim).
#
# All three tools are now ANSI C: as was converted from its 1980 K&R form (every
# definition prototyped, every call site declared, style(9) layout under
# src/vax11-as/.clang-format, matching apsim).  COMPAT is what as and das build
# with; apsim sets its own flags in its Makefile.
#   -std=gnu17  modern C in the GNU dialect.  gnu17 (not strict c17) keeps
#               __STRICT_ANSI__ unset, so glibc still exposes the POSIX.1-2008 /
#               BSD library surface the tools use (openat & the *at family,
#               readlink, strdup, pread, clock_nanosleep, AT_*/O_*/CLD_* ...);
#               it also makes our mixed declarations, __VA_ARGS__ and long long
#               the standard features they now are rather than gnu89 extensions.
#   -fcommon    the as/das globals still rely on tentative-definition merging
#               (apsim no longer does -- its globals are single-sourced)
#   -fwrapv / -fno-strict-aliasing  signed-overflow wrap + type-punning the
#               interpreters depend on (UB in every ISO C -- not a dialect knob)
#
# There are deliberately no -Wno-* entries: as and das both compile without a
# single warning at this level.  The long list that used to live here existed
# only for as's K&R declarations, and every one of those suppressions could hide
# a real LP64 defect -- one of them did.  -Wno-implicit-function-declaration was
# hiding an undeclared Calloc() whose char * return was being truncated to int,
# which is why `as -V` segfaulted on any input large enough to need a second
# token buffer.  Keep this list empty; if something new warns, fix the code.
#
# Paths are relative to a tool directory (src/vax11-<tool>/), which is the CWD
# both for `make -C src/vax11-<tool>` and for a plain `make` run inside it.

CC     ?= cc
# -O2 is the normal build (~10-16% faster interpreter than -O1 with modest code
# growth); the correctness knobs -fwrapv / -fno-strict-aliasing live in COMPAT /
# APSIM_SEMANTIC, independent of this level.  Override for a release/perf build
# (`make OPT=-O3`) or to debug (`make OPT='-O0 -g'`).
OPT    ?= -O2
COMMON  = ../common
BIN     = ../../bin

# Clang used to be unusable for as: it treats a declaration without a prototype
# as a zero-parameter prototype, which miscompiled the K&R call sites, so a
# clang-built as compiled but then failed to parse any input.  Now that every
# function is prototyped that hazard is gone and both compilers work.
#
# -Wparentheses and -Wunused-value earn their keep: they are what exposed
# `e_xtype & XTYPE != XABS` (& binds looser than !=, so it tested the wrong
# bits) and a bare `("Illegal lsym");` that had lost its call verb -- both real
# bugs, fixed in asparse.c rather than silenced.
COMPAT  = -std=gnu17 -fcommon -fwrapv -fno-strict-aliasing
YACC ?= yacc
