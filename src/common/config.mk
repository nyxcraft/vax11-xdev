# Shared build configuration for the VAX-11 host tools (as / das / apsim).
#
# These are pre-ANSI (K&R) C sources.  The COMPAT flags below reproduce the
# original cross-toolchain's proven set so the code builds on a modern host
# compiler:
#   -std=gnu89  pre-ANSI dialect
#   -fcommon    tentative global definitions in shared headers must merge
#   -fwrapv / -fno-strict-aliasing  match the vintage code's assumptions
#   -Wno-*      silence the (expected) noise from old-style declarations
#
# Paths are relative to a tool directory (src/vax11-<tool>/), which is the CWD
# both for `make -C src/vax11-<tool>` and for a plain `make` run inside it.

CC     ?= cc
OPT    ?= -O
COMMON  = ../common
BIN     = ../../bin

COMPAT  = -std=gnu89 -fcommon -fwrapv -fno-strict-aliasing \
          -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-unused-result \
          -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast -Wno-format \
          -Wno-endif-labels -Wno-builtin-declaration-mismatch -Wno-return-type \
          -Wno-implicit-int -Wno-implicit-function-declaration
