#!/bin/sh
# vax11-c2 regression suite.
#
# c2 is a peephole optimizer, so the only thing worth asserting is that the
# code it produces still COMPUTES THE SAME ANSWER.  Every test here compiles C
# with vax11-pcc, runs the assembly through c2, assembles, links and executes
# it under vax11-apsim, and compares the result with the same program built
# WITHOUT c2.  Checking that the output got shorter would pass on an optimizer
# that deleted the program.
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
CC="$BIN/vax11-pcc" C2="$BIN/vax11-c2" AS="$BIN/vax11-as" LD="$BIN/vax11-ld"
SIM="$BIN/vax11-apsim"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

cat > "$tmp/start.s" <<'XEOF'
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
XEOF
"$AS" -melf -o "$tmp/start.o" "$tmp/start.s" 2>/dev/null

# run NAME WANT SOURCE -- build with and without c2; both must give WANT
run() {
	name=$1 want=$2 src=$3
	printf '%s\n' "$src" > "$tmp/t.c"
	"$CC" < "$tmp/t.c" > "$tmp/t.s" 2>/dev/null || { bad "$name" "pcc failed"; return; }
	if ! "$C2" < "$tmp/t.s" > "$tmp/t2.s" 2>"$tmp/e"; then
		bad "$name" "c2 failed: $(head -1 "$tmp/e")"; return
	fi
	for v in t t2; do
		"$AS" -melf -o "$tmp/$v.o" "$tmp/$v.s" 2>"$tmp/ae" \
			|| { bad "$name" "as failed on $v: $(grep -m1 . "$tmp/ae")"; return; }
		"$LD" -o "$tmp/$v.x" -e start "$tmp/start.o" "$tmp/$v.o" 2>/dev/null \
			|| { bad "$name" "ld failed on $v"; return; }
	done
	"$SIM" "$tmp/t.x" >/dev/null 2>&1;  raw=$?
	"$SIM" "$tmp/t2.x" >/dev/null 2>&1; got=$?
	if [ "$raw" != "$want" ]; then bad "$name" "unoptimized gave $raw, wanted $want"
	elif [ "$got" != "$want" ]; then bad "$name" "c2 changed the answer: $got, wanted $want"
	else
		b=$(grep -c . "$tmp/t.s"); a=$(grep -c . "$tmp/t2.s")
		ok "$name" "$want, $b -> $a lines"
	fi
}

run add    13 'f(a,b) int a,b; { return a+b; }'
run loop   40 'f(a,b) int a,b; { int i,s; s=0; for(i=0;i<b;i++) s+=a; return s; }'
run nested 25 'f(a,b) int a,b; { int i,j,s; s=0; for(i=0;i<5;i++) for(j=0;j<5;j++) s++; return s; }'
run cond    8 'f(a,b) int a,b; { return a>b ? a : b; }'
run call   42 'g(x) int x; { return x+2; } f(a,b) int a,b; { return g(a*b); }'
run while  40 'f(a,b) int a,b; { int s,n; s=0; n=b; while(n-->0) s+=a; return s; }'
run switch  3 'f(a,b) int a,b; { switch(a){case 8: return 3; case 5: return 4;} return 0; }'

# The loop rewrite is the point of adopting this version: c2 turns a
# counted loop into the VAX's own add-one-and-branch.  Assert it actually
# happens, so a future c2 that silently stopped doing it is noticed.
printf 'f(a,b) int a,b; { int i,s; s=0; for(i=0;i<b;i++) s+=a; return s; }\n' > "$tmp/l.c"
"$CC" < "$tmp/l.c" 2>/dev/null | "$C2" 2>/dev/null | grep -qE '(^|:)[[:space:]]*(aoblss|aobleq|sobgtr|sobgeq)' \
	&& ok aob "a counted loop becomes aoblss/sobgeq, not cmpl+jlss" \
	|| bad aob "the loop instruction was not generated"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
