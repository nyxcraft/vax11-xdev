#!/bin/sh
# Compile real 4.3BSD libc source with the whole toolchain.
#
# The other suite compiles expressions this file wrote.  This one compiles code
# nobody here wrote, in the quantity and variety pcc was built for, and it is a
# different kind of evidence: a hand-written test exercises what its author
# thought to try, and 137 files of 1986 C exercise what people actually wrote.
#
# Every fix that mattered in this port -- the pointer-in-int symbol hash, the
# varargs diagnostics, the N_TEXT|N_EXT relocation -- was found by running code
# rather than by reading it.  This is the largest available supply of code to
# run.
#
# Skips cleanly when the 4.3BSD tree is absent, since it is not part of the
# repository.
BSD=${BSD43:-$HOME/bsd/4.3}
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
CPP="$BIN/vax11-cpp" CC="$BIN/vax11-pcc" AS="$BIN/vax11-as"

if [ ! -d "$BSD/usr/src/lib/libc/gen" ]; then
	echo "libc       SKIP  4.3BSD tree absent (set BSD43=... to run)"
	exit 0
fi

tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT

# 4.3 splits its headers: /usr/include has the C library ones, and sys/h,
# sys/vax, sys/netinet are reached as <sys/...>, <machine/...>, <netinet/...>.
# The compiler is a cross tool, so these must come from the TARGET tree and
# never from the build host -- preprocessing VAX source against the host's
# headers gets the wrong word sizes and does it silently.
mkdir -p "$tmp/inc"
ln -sfn "$BSD/usr/src/sys/h"       "$tmp/inc/sys"
ln -sfn "$BSD/usr/src/sys/vax"     "$tmp/inc/machine"
ln -sfn "$BSD/usr/src/sys/netinet" "$tmp/inc/netinet"
ln -sfn "$BSD/usr/src/sys/net"     "$tmp/inc/net"
INC="-I$BSD/usr/include -I$tmp/inc"

ok=0 asm=0 cppfail=0 reject=0 crash=0
for f in "$BSD"/usr/src/lib/libc/gen/*.c \
	 "$BSD"/usr/src/lib/libc/stdio/*.c \
	 "$BSD"/usr/src/lib/libc/compat-4.1/*.c \
	 "$BSD"/usr/src/lib/libc/net/*.c; do
	[ -f "$f" ] || continue
	n=$(basename "$f")

	if ! "$CPP" $INC -Dvax "$f" > "$tmp/x.i" 2>/dev/null; then
		cppfail=$((cppfail + 1)); echo "  cpp failed:  $n"; continue
	fi

	"$CC" < "$tmp/x.i" > "$tmp/x.s" 2>/dev/null; rc=$?

	# A crash is categorically worse than a rejection: a compiler that dies
	# has no diagnostic to offer, and every such failure in this port has
	# been an LP64 pointer bug rather than a limitation.
	if [ $rc -ge 128 ]; then
		crash=$((crash + 1)); echo "  CRASHED:     $n (signal $((rc - 128)))"
	elif [ $rc -ne 0 ]; then
		reject=$((reject + 1)); echo "  rejected:    $n"
	else
		ok=$((ok + 1))
		"$AS" -o "$tmp/x.o" "$tmp/x.s" 2>/dev/null \
			&& asm=$((asm + 1)) || echo "  as failed:   $n"
	fi
done

total=$((ok + reject + crash + cppfail))
printf 'libc       %d/%d compiled, %d assembled' "$ok" "$total" "$asm"
[ "$reject" = 0 ] && [ "$crash" = 0 ] && [ "$cppfail" = 0 ] \
	&& { echo " -- all clean"; exit 0; }
echo " -- $reject rejected, $crash crashed, $cppfail cpp failures"
exit 1
