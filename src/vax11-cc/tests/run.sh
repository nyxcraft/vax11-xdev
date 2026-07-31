#!/bin/sh
# vax11-cc regression suite.
#
# The driver's whole job is to find the other passes and hand them the right
# arguments, so that is what these test: which programs it actually runs, and
# that the result of running them is a working object file.  A driver that
# silently found the WRONG cpp would pass any test that only looked at exit
# status, which is why several of these redirect a pass to /bin/false and
# require the failure.
here=$(cd "$(dirname "$0")" && pwd); BIN=$(cd "$here/../../../bin" && pwd)
CC="$BIN/vax11-cc" NM="$BIN/vax11-nm"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

printf 'int add(a,b) int a,b; { return a+b; }\n' > "$tmp/a.c"
printf 'f(a,b) int a,b; { int i,s; s=0; for(i=0;i<b;i++) s+=a; return s; }\n' > "$tmp/loop.c"

# ---- 1: -c produces an object that really defines the function -----------
(cd "$tmp" && "$CC" -c a.c) 2>"$tmp/e"
if [ -f "$tmp/a.o" ] && "$NM" "$tmp/a.o" 2>/dev/null | grep -q ' T _add'; then
	ok compile "-c runs cpp, the compiler and as, and _add is defined"
else
	bad compile "no a.o with _add: $(head -1 "$tmp/e")"
fi

# ---- 2: -S stops at assembly --------------------------------------------
rm -f "$tmp/a.s"
(cd "$tmp" && "$CC" -S a.c) 2>/dev/null
grep -q '_add' "$tmp/a.s" 2>/dev/null \
	&& ok dashS "-S stops after the compiler and leaves .s" \
	|| bad dashS "no assembly produced"

# ---- 3: -E preprocesses only --------------------------------------------
out=$( (cd "$tmp" && "$CC" -E a.c) 2>/dev/null )
case $out in
*"int add"*) ok dashE "-E runs cpp alone and writes to stdout";;
*) bad dashE "[$out]";;
esac

# ---- 4: -O puts c2 in the pipeline --------------------------------------
# Checked by the RESULT, not by watching the process: c2 turns this counted
# loop into the VAX's own add-one-and-branch, which nothing else emits.
(cd "$tmp" && "$CC" -S loop.c) 2>/dev/null; cp "$tmp/loop.s" "$tmp/plain.s"
(cd "$tmp" && "$CC" -O -S loop.c) 2>/dev/null
if grep -qE '(^|:)[[:space:]]*(aoblss|aobleq|sobgtr|sobgeq)' "$tmp/loop.s" \
   && ! grep -qE '(^|:)[[:space:]]*(aoblss|aobleq|sobgtr|sobgeq)' "$tmp/plain.s"; then
	ok dashO "-O runs c2: the loop becomes aoblss, and without -O it does not"
else
	bad dashO "c2 did not change the loop"
fi

# ---- 5: every pass is reached through the environment --------------------
# Point one at /bin/false and the compile must fail.  This is the test that
# distinguishes "found the right pass" from "found A pass"; without it, a
# driver with a compiled-in /usr/old/libexec/ccom that happened to exist would
# look identical to a correct one.
for v in VAX11_CPP VAX11_CCOM VAX11_AS; do
	rm -f "$tmp/a.o"
	(cd "$tmp" && env $v=/bin/false "$CC" -c a.c) >/dev/null 2>&1
	[ -f "$tmp/a.o" ] && { bad envover "$v was ignored"; break; }
done
[ "$fail" = 0 ] && ok envover "VAX11_CPP/CCOM/AS each really select the pass run"

# ---- 6: the pass names follow the driver's own name ----------------------
# Installed as foo-cc it must look for foo-cpp and foo-pcc, so two toolchains
# side by side cannot be crossed.  Build a fake family out of symlinks and
# check that a deliberately broken member is the one that gets run.
mkdir -p "$tmp/fam"
cp "$CC" "$tmp/fam/foo-cc"
for t in cpp pcc c2 as ld; do ln -sf "$BIN/vax11-$t" "$tmp/fam/foo-$t"; done
rm -f "$tmp/a.o"
(cd "$tmp" && "$tmp/fam/foo-cc" -c a.c) 2>/dev/null
if [ -f "$tmp/a.o" ] && "$NM" "$tmp/a.o" 2>/dev/null | grep -q ' T _add'; then
	ln -sf /bin/false "$tmp/fam/foo-pcc"
	rm -f "$tmp/a.o"
	(cd "$tmp" && "$tmp/fam/foo-cc" -c a.c) >/dev/null 2>&1
	[ -f "$tmp/a.o" ] \
		&& bad prefix "foo-cc did not run foo-pcc" \
		|| ok prefix "foo-cc drives foo-cpp/foo-pcc, not vax11-*"
else
	bad prefix "foo-cc could not compile through its own family"
fi

# ---- 7: no absolute paths are compiled in -------------------------------
# The point of the rewrite.  The Berkeley driver named /usr/old/libexec/ccom
# and friends in pathnames.h; if any such string is still in the binary then
# some path is being trusted that has nothing to do with where this toolchain
# actually is.
found=$(strings "$CC" 2>/dev/null | grep -E '^/(usr|lib|bin)/' | grep -v '^/proc/self/exe$' | head -5)
[ -z "$found" ] \
	&& ok nopaths "no compiled-in /usr, /lib or /bin pathname" \
	|| bad nopaths "still present: $(echo $found)"

# The remaining tests need the OTHER half of the driver -- the ld line
# (-X crt0 ... -lc) and running the result -- so build a tiny self-contained
# universe: a crt0 that calls main and a one-file libc of write()/exit() chmk
# stubs.  Tests 1-7 stop at .o and never exercise the link; nothing else in the
# tree does either (the bootstrap links by hand), which is why it lives here.
AS="$BIN/vax11-as"; SIM="$BIN/vax11-apsim"
cat > "$tmp/crt0.s" <<'EOF'
	.globl	start
	.globl	_main
	.globl	__univ
start:	.word	0
	calls	$0,_main
	pushl	r0
	calls	$1,_exit
	halt
EOF
cat > "$tmp/libc.s" <<'EOF'
	.globl	_write
_write:	.word	0
	chmk	$4
	ret
	.globl	_exit
_exit:	.word	0
	chmk	$1
	ret
EOF
"$AS" -o "$tmp/crt0.o" "$tmp/crt0.s" 2>/dev/null
"$AS" -o "$tmp/libc.o" "$tmp/libc.s" 2>/dev/null
( cd "$tmp" && "$BIN/vax11-ar" rc libc.a libc.o ) 2>/dev/null
printf 'main() { write(1, "cc-e2e\\n", 7); return 3; }\n' > "$tmp/hello.c"

# ---- 8: the link path -- compile, link with crt0 and -lc, and RUN ---------
# The exit status IS the program's own return, so a mislinked binary shows up
# as the wrong answer, not merely a non-zero status.
( cd "$tmp" && VAX11_CRT0="$tmp/crt0.o" "$CC" --universe=bsd43 -o hello hello.c -L. -lc ) 2>"$tmp/e"
out=$(VAX11_UNIVERSE=bsd43 "$SIM" "$tmp/hello" 2>/dev/null); rc=$?
if [ "$out" = "cc-e2e" ] && [ "$rc" = 3 ]; then
	ok linkrun "cc drives ld -X crt0 ... -lc; the binary runs and returns 3"
else
	bad linkrun "out=[$out] rc=$rc: $(head -1 "$tmp/e")"
fi

# ---- 9: --universe bakes the runtime id, and it differs by era ------------
( cd "$tmp" && VAX11_CRT0="$tmp/crt0.o" "$CC" --universe=32v   -o h32 hello.c -L. -lc ) 2>/dev/null
( cd "$tmp" && VAX11_CRT0="$tmp/crt0.o" "$CC" --universe=bsd43 -o h43 hello.c -L. -lc ) 2>/dev/null
u32=$("$NM" "$tmp/h32" 2>/dev/null | awk '/__univ/{print $1}')
u43=$("$NM" "$tmp/h43" 2>/dev/null | awk '/__univ/{print $1}')
if [ -n "$u32" ] && [ -n "$u43" ] && [ "$u32" != "$u43" ]; then
	ok universe "--universe stamps __univ (32v=$u32 bsd43=$u43), distinct per era"
else
	bad universe "__univ not distinct per era: 32v=[$u32] bsd43=[$u43]"
fi

# ---- 10: the universe reaches cpp too, through the environment ------------
# cc exports VAX11_UNIVERSE to every child, so cpp's era follows the universe:
# an unterminated #ifdef is an error under bsd43 (the check is 4.2BSD+), but
# accepted under 32v.  This proves the setting is propagated, not just used here.
printf '#ifdef X\n int v;\n' > "$tmp/open.c"		# deliberately no #endif
( cd "$tmp" && "$CC" --universe=32v   -c -o open.o open.c ) >/dev/null 2>&1; r32=$?
( cd "$tmp" && "$CC" --universe=bsd43 -c -o open.o open.c ) >/dev/null 2>&1; r43=$?
if [ "$r32" = 0 ] && [ "$r43" != 0 ]; then
	ok tocpp "the universe reaches cpp: 32v accepts an open #ifdef, bsd43 rejects it"
else
	bad tocpp "cpp era not driven by the universe: 32v rc=$r32 bsd43 rc=$r43"
fi

# ---- 11: the universe does NOT change the object format -------------------
# The universe is a RUNTIME property (__univ); tying the a.out format to it
# would stop objects linking against the one universal libc, so the format must
# be identical whatever the universe.  (--std is the separate, explicit axis.)
( cd "$tmp" && "$CC" --universe=32v   -c -o o32.o hello.c ) 2>/dev/null
( cd "$tmp" && "$CC" --universe=bsd43 -c -o o43.o hello.c ) 2>/dev/null
m32=$(od -An -tx1 -N2 "$tmp/o32.o" | tr -d ' ')
m43=$(od -An -tx1 -N2 "$tmp/o43.o" | tr -d ' ')
if [ -n "$m32" ] && [ "$m32" = "$m43" ]; then
	ok uniform "object format is universe-independent ($m32); the universal libc links"
else
	bad uniform "the universe changed the object format: 32v=$m32 bsd43=$m43"
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
