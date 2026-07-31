#!/bin/sh
# vax11-libc regression suite.
#
# Each test is a small K&R C program linked against the built libc and crt0 and
# run under the matching apsim personality.  The point is that the library
# HOSTS C -- stdio, malloc, the syscall ABI and setjmp all work on a real
# program -- not that any one function returns the right value in isolation.
univ=${1:-32v}
here=$(cd "$(dirname "$0")" && pwd); D=$(cd "$here/.." && pwd)
BIN=$(cd "$D/../../bin" && pwd)
CPP="$BIN/vax11-cpp" PCC="$BIN/vax11-pcc" AS="$BIN/vax11-as"
LD="$BIN/vax11-ld" SIM="$BIN/vax11-apsim" NM="$BIN/vax11-nm"
# ONE universal library; the universe is chosen at link with --universe
LIB="$D/build/libc.a" CRT0="$D/build/crt0.o"
INC="-I$D/include"

fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-10s ok    %s\n' "$1" "$2"; }
bad() { printf '%-10s FAIL  %s\n' "$1" "$2"; fail=1; }

# run NAME WANT SOURCE -- compile, link, run under apsim, check exit status
run() {
	name=$1 want=$2 src=$3
	printf '%s\n' "$src" > "$tmp/t.c"
	if ! "$CPP" $INC -Dvax "$tmp/t.c" 2>/dev/null | "$PCC" 2>"$tmp/e" > "$tmp/t.s"; then
		bad "$name" "pcc: $(head -1 "$tmp/e")"; return; fi
	"$AS" -o "$tmp/t.o" "$tmp/t.s" 2>/dev/null || { bad "$name" "as failed"; return; }
	"$LD" --universe=$univ -o "$tmp/t" "$CRT0" "$tmp/t.o" "$LIB" 2>"$tmp/e" \
		|| { bad "$name" "ld: $(head -1 "$tmp/e")"; return; }
	( cd "$tmp" && VAX11_UNIVERSE=$univ "$SIM" "$tmp/t" >/dev/null 2>&1 ); got=$?
	[ "$got" = "$want" ] && ok "$name" "runs under $univ -> $want" \
			     || bad "$name" "got $got, wanted $want"
}

# stdio + malloc + string
run stdio 42 'main() {
	char *p; int i, s;
	p = malloc(64); strcpy(p, "hosted");
	if (strlen(p) != 6) exit(1);
	for (s = 0, i = 1; i <= 10; i++) s += i;
	printf("%s sum=%d\n", p, s);
	free(p);
	exit(s == 55 ? 42 : 1);
}'

# the syscall ABI: creat/write/open/read/close/unlink through the stubs
run syscall 42 'main() {
	int fd, n; char b[32];
	fd = creat("libc.tmp", 0644); if (fd < 0) exit(1);
	write(fd, "abi", 3); close(fd);
	fd = open("libc.tmp", 0); if (fd < 0) exit(2);
	n = read(fd, b, sizeof b); close(fd); unlink("libc.tmp");
	exit(n == 3 && b[0] == 97 ? 42 : 3);
}'

# stat -- exercises the generated __univ-dispatched NUMBER (18 before 4.2, 38
# from 4.2 on).  We check the call reaches a working syscall on each kernel, not
# the struct layout (which also moved -- a separate concern from the number).
run stat 42 'main() {
	char buf[144];		/* wider than any era struct stat */
	exit(stat(".", buf) == 0 ? 42 : 1);
}'

# fork + wait -- exercises the __univ-dispatched fork (32V tests r1 before the
# carry, 3BSD checks carry then jlbc): child _exit(7), parent reads it back.
run fork 42 'main() {
	int pid, st;
	pid = fork();
	if (pid == 0) _exit(7);
	if (pid < 0) exit(1);
	wait(&st);
	exit((st >> 8) == 7 ? 42 : 2);
}'

# setjmp/longjmp -- fidelity, as a test.  32V/V7 shipped longjmp broken (it
# returns garbage, not the passed value); 3BSD fixed it.  The one universal
# libc keeps both, dispatched on __univ, so the test asserts each era's ACTUAL
# behavior: 3bsd+ delivers 42, v7 does NOT.  Either way the run exits 42 when
# the library is faithful to its universe.
run setjmp 42 '#include <setjmp.h>
extern int __univ;
jmp_buf jb;
sub() { longjmp(jb, 42); }
main() {
	int v;
	v = setjmp(jb);
	if (v == 0) sub();
	if (__univ >= 30) exit(v == 42 ? 42 : 1);	/* fixed: value delivered */
	else exit(v != 42 ? 42 : 1);			/* v7: authentically broken */
}'

# signal + setjmp + longjmp -- the trio the design flags as the one ccom cannot
# do without: it folds floating constants with the HOST arithmetic and recovers
# from an overflow trap by longjmp-ing out of a SIGFPE handler.  Deliver the
# signal with kill() so the test does not depend on how a trap is raised.
run signal 42 '#include <signal.h>
#include <setjmp.h>
jmp_buf jb;
handler() { longjmp(jb, 42); }
main() {
	signal(SIGFPE, handler);
	if (setjmp(jb) == 0) { kill(getpid(), SIGFPE); exit(1); }
	exit(42);
}'

# fprintf to stderr and buffered stdout both reach their fds
run streams 42 '#include <stdio.h>
main() {
	fprintf(stderr, "to stderr\n");
	printf("to stdout\n");
	fflush(stdout);
	exit(42);
}'

# __univ: ld stamps the era id as an absolute symbol, crt0 copies it into the C
# cell, the program reads it back.  Rather than hard-code a per-universe id
# (which drifts as universes are added), assert the RUNTIME value equals what ld
# actually STAMPED -- read straight from the linked binary with nm.  That tests
# the crt0 hand-off itself and holds for every universe with no table to keep.
printf 'extern int __univ;\nmain() { exit(__univ & 0xff); }\n' > "$tmp/u.c"
if "$CPP" $INC -Dvax "$tmp/u.c" 2>/dev/null | "$PCC" 2>/dev/null > "$tmp/u.s" \
   && "$AS" -o "$tmp/u.o" "$tmp/u.s" 2>/dev/null \
   && "$LD" --universe=$univ -o "$tmp/u" "$CRT0" "$tmp/u.o" "$LIB" 2>/dev/null; then
	stamp=$("$NM" "$tmp/u" | awk '$3=="__univ"{print $1; exit}')
	want=$(printf '%d' "0x${stamp:-0}")
	( cd "$tmp" && VAX11_UNIVERSE=$univ "$SIM" "$tmp/u" >/dev/null 2>&1 ); got=$?
	{ [ -n "$stamp" ] && [ "$got" = "$((want & 255))" ]; } \
		&& ok univ "crt0 delivers ld's stamped __univ ($want) to the program" \
		|| bad univ "ld stamped $want, program saw $got"
else
	bad univ "could not build the __univ probe"
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
