#!/bin/sh
# Compile real libc source from EVERY K&R universe pcc serves -- System III and
# 32V through 4.3BSD-Reno, plus Research v8-v10 -- not just one release.
#
# This is the universe dimension of the pcc audit made concrete.  pcc emits no
# era-specific code (the VAX ABI -- int 4, long 4, pointer 4, the calling
# sequence -- is stable across all of these), so the claim is that ONE compiler
# compiles ALL of their source.  A hand-written test exercises what its author
# thought to try; a sweep of real 1979-1990 C exercises what people wrote.
#
# A CRASH is a compiler bug and fails the suite -- every crash found in this port
# was an LP64 host-portability bug, not a limitation.  A reject is almost always
# a header the minimal include path did not supply (e.g. u_int from <sys/types.h>)
# and is only counted, not failed; the crash count is the invariant.
#
# Each era's tree is external to this repo; the sweep skips any that are absent
# and skips entirely when none are present.  Override ROOT_<era> to relocate one.
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
CPP="$BIN/vax11-cpp" CC="$BIN/vax11-pcc"
tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT

crashes=0 ran=0

# sweep ERA  TREE-ROOT  GEN-SUBDIR
sweep() {
	era=$1 root=$2 gen=$3
	[ -d "$root/$gen" ] || return 0
	ran=1
	inc="-I$root/usr/include"; [ -d "$root/usr/include" ] || inc="-I$root/include"
	ok=0 rej=0 crash=0 skip=0
	for f in "$root/$gen"/*.c; do
		[ -f "$f" ] || continue
		"$CPP" $inc -Dvax "$f" > "$tmp/x.i" 2>/dev/null \
			|| { skip=$((skip + 1)); continue; }
		"$CC" < "$tmp/x.i" > "$tmp/x.s" 2>/dev/null; rc=$?
		if [ $rc -ge 128 ]; then
			crash=$((crash + 1)); echo "  CRASH  $era/$(basename "$f") (signal $((rc - 128)))"
		elif [ $rc -ne 0 ]; then
			rej=$((rej + 1))
		else
			ok=$((ok + 1))
		fi
	done
	crashes=$((crashes + crash))
	printf '  %-6s ok=%-4d reject=%-3d crash=%-2d (cpp-skip %d)\n' \
		"$era" "$ok" "$rej" "$crash" "$skip"
}

sweep sys3  "${ROOT_SYS3:-$HOME/unix/sys3}"      usr/src/lib/libc/vax/gen
sweep svr2  "${ROOT_SVR2:-$HOME/unix/svr2}"      usr/src/lib/libc/port/gen
sweep 32v   "${ROOT_32V:-$HOME/unix/32v}"        usr/src/libc/gen
sweep 3bsd  "${ROOT_3BSD:-$HOME/bsd/3bsd}"       usr/src/libc/gen
sweep 4.0   "${ROOT_40:-$HOME/bsd/4.0}"          usr/src/libc/gen
sweep 4.1   "${ROOT_41:-$HOME/bsd/4.1}"          usr/src/libc/gen
sweep 4.2   "${ROOT_42:-$HOME/bsd/4.2}"          usr/src/lib/libc/gen
sweep 4.3   "${ROOT_43:-$HOME/bsd/4.3}"          usr/src/lib/libc/gen
sweep tahoe "${ROOT_TAHOE:-$HOME/bsd/4.3tahoe}"  usr/src/lib/libc/gen
sweep reno  "${ROOT_RENO:-$HOME/bsd/4.3reno}"    usr/src/lib/libc/gen
sweep v8    "${ROOT_V8:-$HOME/unix/v8}"          usr/src/libc/gen
sweep v9    "${ROOT_V9:-$HOME/unix/v9}"          libc/gen
sweep v10   "${ROOT_V10:-$HOME/unix/v10}"        libc/gen

if [ "$ran" = 0 ]; then
	echo "eras       SKIP  no era libc trees found (set ROOT_32V=... etc.)"
	exit 0
fi
[ "$crashes" = 0 ] \
	&& echo "eras       ok    every present era's libc/gen compiled without a crash" \
	|| echo "eras       FAIL  $crashes crash(es) compiling real era source"
exit $([ "$crashes" = 0 ] && echo 0 || echo 1)
