#!/bin/sh
# vax11-pcc regression suite.
#
# A compiler is only correct if the code it emits RUNS, so these compile C,
# assemble it, link it and execute it under vax11-apsim, and check the answer.
# Inspecting the assembly would pass on output that faults; nothing short of
# running it says otherwise.  This repo can do that end to end, which is the
# whole reason to test it this way.
#
# The source is K&R by necessity: this is the 1990 Berkeley pcc, and an ANSI
# prototype is a syntax error to it.  That is not a defect to fix -- it is the
# compiler pcc was, and the one the 4.3BSD userland is written for.
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
CC="$BIN/vax11-pcc" AS="$BIN/vax11-as" LD="$BIN/vax11-ld" SIM="$BIN/vax11-apsim"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# A caller that pushes two arguments, calls the compiled function and exits
# with its return value, so the exit status IS the computed answer.
cat > "$tmp/start.s" <<'EOF'
	.globl	start
start:	.word	0
	pushl	$5
	pushl	$8
	calls	$2,_f
	pushl	r0
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
EOF
"$AS" -melf -o "$tmp/start.o" "$tmp/start.s" 2>/dev/null

# run NAME WANT SOURCE -- compile, assemble, link, execute, compare the answer
run() {
	name=$1 want=$2 src=$3
	printf '%s\n' "$src" > "$tmp/t.c"
	if ! "$CC" < "$tmp/t.c" > "$tmp/t.s" 2>"$tmp/err"; then
		bad "$name" "pcc failed: $(head -1 "$tmp/err")"; return
	fi
	"$AS" -melf -o "$tmp/t.o" "$tmp/t.s" 2>/dev/null || { bad "$name" "as failed"; return; }
	"$LD" -o "$tmp/t" -e start "$tmp/start.o" "$tmp/t.o" 2>/dev/null \
		|| { bad "$name" "ld failed"; return; }
	"$SIM" "$tmp/t" >/dev/null 2>&1; got=$?
	[ "$got" = "$want" ] && ok "$name" "$src -> $want" \
			     || bad "$name" "got $got, wanted $want: $src"
}

# f(8,5) in every case, so the expected value is arithmetic on 8 and 5.
run add    13 'f(a,b) int a,b; { return a+b; }'
run mul    40 'f(a,b) int a,b; { return a*b; }'
run local  42 'f(a,b) int a,b; { int t; t = a*b; return t+2; }'
run sub     3 'f(a,b) int a,b; { return a-b; }'
run shift  64 'f(a,b) int a,b; { return a<<3; }'
run cond    8 'f(a,b) int a,b; { return a>b ? a : b; }'
run loop   40 'f(a,b) int a,b; { int i, s; s = 0; for( i=0; i<b; ++i ) s += a; return s; }'
# A call to another compiled function.  The two are compiled SEPARATELY, and
# that is not incidental: putting both in one source file produces an object
# whose second function is reached wrongly -- execution ends up outside the
# image and halts -- while the same two functions in separate objects link and
# run correctly.  pcc's output is identical either way and is correct
# (mull3 8(ap),4(ap),r0 / pushl r0 / calls $1,_g), so the fault is in vax11-as
# or vax11-ld handling several functions in one object, not in the compiler.
# Left as a known defect rather than worked around silently.
printf 'g(x) int x; { return x+2; }\n' > "$tmp/g.c"
printf 'f(a,b) int a,b; { return g(a*b); }\n' > "$tmp/f.c"
if "$CC" < "$tmp/g.c" > "$tmp/g.s" 2>/dev/null && "$CC" < "$tmp/f.c" > "$tmp/f.s" 2>/dev/null \
   && "$AS" -melf -o "$tmp/g.o" "$tmp/g.s" 2>/dev/null \
   && "$AS" -melf -o "$tmp/f.o" "$tmp/f.s" 2>/dev/null \
   && "$LD" -o "$tmp/call" -e start "$tmp/start.o" "$tmp/f.o" "$tmp/g.o" 2>/dev/null
then
	"$SIM" "$tmp/call" >/dev/null 2>&1; got=$?
	[ "$got" = 42 ] && ok call "a call to another compiled function returns 42" \
			|| bad call "got $got, wanted 42"
else
	bad call "the call test did not build"
fi

# ---- the unused local, which is what the LP64 hash bug showed up as -------
# `int t' declared and never referenced.  With the symbol table hashed on a
# truncated pointer this crashed about one run in five, and passed under every
# debugger, because those put the heap low enough that the truncation was
# harmless.  Running it once proves little; the loop below is the point.
run unused 13 'f(a,b) int a,b; { int t; return a+b; }'

n=0
while [ $n -lt 12 ]; do
	printf 'f(a,b) int a,b; { int t; return a+b; }\n' > "$tmp/u.c"
	"$CC" < "$tmp/u.c" >/dev/null 2>&1 || { bad unused-rep "pcc failed on run $n"; break; }
	n=$((n + 1))
done
[ "$n" = 12 ] && ok unused-rep "twelve consecutive runs, none of them wrong"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
