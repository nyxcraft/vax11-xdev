# Shared build configuration for the VAX-11 host tools (as / das / apsim).
#
# The as/das sources are vintage (K&R-era) C; apsim is modern C.  The COMPAT
# flags below build the whole set cleanly on a current host compiler:
#   -std=gnu17  modern C in the GNU dialect.  gnu17 (not strict c17) keeps
#               __STRICT_ANSI__ unset, so glibc still exposes the POSIX.1-2008 /
#               BSD library surface the tools use (openat & the *at family,
#               readlink, strdup, pread, clock_nanosleep, AT_*/O_*/CLD_* ...);
#               it also makes our mixed declarations, __VA_ARGS__ and long long
#               the standard features they now are rather than gnu89 extensions.
#   -fcommon    the vintage as/das globals rely on tentative-definition merging
#               (apsim no longer does -- its globals are single-sourced)
#   -fwrapv / -fno-strict-aliasing  signed-overflow wrap + type-punning the
#               interpreters depend on (UB in every ISO C -- not a dialect knob)
#   -Wno-*      silence the expected noise from the old-style as/das declarations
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

# as/das are built by GCC.  Clang is deliberately NOT accommodated here: it
# treats a declaration without a prototype as a zero-parameter prototype, which
# miscompiles this K&R code's call sites -- a clang-built as compiles but then
# fails to parse any input.  Its ~85 -Wdeprecated-non-prototype warnings are the
# signal for that, so they are left loud rather than suppressed; silencing them
# would turn a visible problem into a silently broken assembler.  (apsim, which
# is modern C, does build clean under both compilers.)
#
# -Wparentheses and -Wunused-value are likewise NOT suppressed.  They earn their
# keep: they are what exposed `e_xtype & XTYPE != XABS` (& binds looser than !=,
# so it tested the wrong bits) and a bare `("Illegal lsym");` that had lost its
# call verb -- both real bugs, fixed in asparse.c rather than silenced.
COMPAT  = -std=gnu17 -fcommon -fwrapv -fno-strict-aliasing \
          -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-unused-result \
          -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast -Wno-format \
          -Wno-endif-labels -Wno-builtin-declaration-mismatch -Wno-return-type \
          -Wno-implicit-int -Wno-implicit-function-declaration
