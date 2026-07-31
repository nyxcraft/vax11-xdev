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


# bitopt is OFF by default and -b turns it on.  CSRG disabled this
# transformation outright in c21.c 4.25 after it trapped the kernel: JBC/JBS on
# a memory operand touch the longword containing the bit, so a bit test on an
# object at the end of a page reaches into the next one.  Quasijarus branched
# before that delta and still had it live, which is why the default here is a
# decision rather than an inheritance.
printf 'f(a) int a; { if (a & 8) return 1; return 0; }\n' > "$tmp/b.c"
"$CC" < "$tmp/b.c" > "$tmp/b.s" 2>/dev/null
off=$("$C2"    < "$tmp/b.s" 2>/dev/null | grep -cE '(^|:)[[:space:]]*(jbc|jbs|jlbc|jlbs)')
on=$( "$C2" -b < "$tmp/b.s" 2>/dev/null | grep -cE '(^|:)[[:space:]]*(jbc|jbs|jlbc|jlbs)')
[ "$off" = 0 ] && [ "$on" -gt 0 ] \
	&& ok bitopt "off by default (CSRG 4.25), -b restores it" \
	|| bad bitopt "default emitted $off jbc/jbs, -b emitted $on"


# The distance guard.  SOB/AOB carry a byte displacement; this c2 was written
# against an assembler that relaxes an out-of-range one by tunnelling, and
# vax11-as does not -- it says "Branch too far" and stops.  So CSRG's guard is
# back: decline the transformation when the target is more than eight
# instructions away.  A loop with a large body must therefore NOT become a
# loop instruction, and -r (assembler relaxes) must let it.
{ printf 'f(a,b) int a,b; { int i,s; s=0;\n for(i=0;i<b;i++) {\n'
  i=0; while [ $i -lt 12 ]; do printf '  s+=a; s^=i; s-=b;\n'; i=$((i+1)); done
  printf ' }\n return s; }\n'; } > "$tmp/big.c"
"$CC" < "$tmp/big.c" > "$tmp/big.s" 2>/dev/null
g=$("$C2"    < "$tmp/big.s" 2>/dev/null | grep -cE '(^|:)[[:space:]]*(sobgtr|sobgeq|aoblss|aobleq)')
r=$("$C2" -r < "$tmp/big.s" 2>/dev/null | grep -cE '(^|:)[[:space:]]*(sobgtr|sobgeq|aoblss|aobleq)')
[ "$g" = 0 ] && [ "$r" -gt 0 ] \
	&& ok sobguard "a far loop target declines sob/aob; -r allows it" \
	|| bad sobguard "guarded emitted $g, -r emitted $r"

# and the guarded output must assemble, which is the whole point
"$C2" < "$tmp/big.s" > "$tmp/big2.s" 2>/dev/null
"$AS" -melf -o "$tmp/big2.o" "$tmp/big2.s" 2>"$tmp/bae" \
	&& ok sobasm "and the guarded output assembles" \
	|| bad sobasm "$(grep -m1 . "$tmp/bae")"

# c2 is universe-INDEPENDENT: it rewrites VAX assembly into VAX assembly using
# only base-ISA instructions (aoblss, sobgeq, ...) valid on every VAX and in
# every era, and it neither reads $VAX11_UNIVERSE nor needs a universe.  So one
# c2-optimized program, linked and run for a spread of universes, must compute
# the same answer -- the object format is as's job (--std) and the runtime era
# ld's (__univ), both downstream of c2.  (a.out here, not -melf, so ld converts
# to each era's native format.)
"$CC" < "$tmp/l.c" 2>/dev/null | "$C2" 2>/dev/null > "$tmp/u2.s"
"$AS" -o "$tmp/u2.o" "$tmp/u2.s" 2>/dev/null
"$AS" -o "$tmp/ustart.o" "$tmp/start.s" 2>/dev/null
uneutral=yes
for v in 32v sys3 3bsd bsd42 bsd43 bsd43tahoe ultrix net2; do
	"$LD" --universe="$v" -o "$tmp/u.$v" -e start "$tmp/ustart.o" "$tmp/u2.o" 2>/dev/null
	"$SIM" --universe="$v" "$tmp/u.$v" >/dev/null 2>&1
	[ $? = 40 ] || { uneutral="$v changed the answer"; break; }
done
[ "$uneutral" = yes ] \
	&& ok universe "the optimized loop computes 40 under 32v..net2 alike (era-neutral)" \
	|| bad universe "$uneutral"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
