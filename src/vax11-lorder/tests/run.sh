#!/bin/sh
# vax11-lorder regression suite.
#
# The output is only useful as tsort(1) input, so most of these check the
# PROPERTY the pairs are supposed to have -- every referenced object sorts
# after the object that references it -- rather than the exact text.
here=$(cd "$(dirname "$0")" && pwd); BIN=$(cd "$here/../../../bin" && pwd)
LO="$BIN/vax11-lorder" AS="$BIN/vax11-as"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# a calls b, b calls c, d stands alone
printf '\t.globl\t_a\n_a:\t.word 0\n\tcalls\t$0,_b\n\tret\n' > "$tmp/a.s"
printf '\t.globl\t_b\n_b:\t.word 0\n\tcalls\t$0,_c\n\tret\n' > "$tmp/b.s"
printf '\t.globl\t_c\n_c:\t.word 0\n\tret\n' > "$tmp/c.s"
printf '\t.globl\t_d\n_d:\t.word 0\n\tret\n' > "$tmp/d.s"
for f in a b c d; do "$AS" -o "$tmp/$f.o" "$tmp/$f.s" 2>/dev/null; done

# ---- the dependency order is what a one-pass linker needs ---------------
# A member is only pulled if something is undefined by the time ld reaches it,
# so a caller must precede what it calls.  Assert exactly that for every pair.
(cd "$tmp" && "$LO" a.o b.o c.o d.o > pairs.txt 2>lo.err)
(cd "$tmp" && tsort < pairs.txt > order.txt 2>/dev/null)
bador=
while read x y; do
	[ "$x" = "$y" ] && continue
	ix=$(grep -n "^$x\$" "$tmp/order.txt" | cut -d: -f1)
	iy=$(grep -n "^$y\$" "$tmp/order.txt" | cut -d: -f1)
	[ -n "$ix" ] && [ -n "$iy" ] && [ "$ix" -lt "$iy" ] || bador="$bador $x>$y"
done < "$tmp/pairs.txt"
[ -z "$bador" ] \
	&& ok order "every caller sorts before what it calls" \
	|| bad order "out of order:$bador"

# ---- an object nothing needs must still survive -------------------------
# lorder echoes each file as a pair with itself for this reason; without it an
# object that neither defines nor references anything used would vanish from
# tsort's output and never reach the archive.
grep -q '^d\.o$' "$tmp/order.txt" \
	&& ok isolated "an object with no dependencies still reaches tsort" \
	|| bad isolated "d.o was dropped"

# ---- one argument is a special case -------------------------------------
got=$( (cd "$tmp" && "$LO" a.o) )
[ "$got" = "a.o a.o" ] \
	&& ok single "a single file is named twice" \
	|| bad single "[$got]"

# ---- only T and D count as definitions ----------------------------------
# BSD's lorder matches " T " and " D " and nothing else.  A common symbol (C)
# is storage the linker can merge, not a definition that makes one object
# depend on another, and counting it invents edges that are not there.
printf '\t.comm\t_shared,4\n\t.globl\t_e\n_e:\t.word 0\n\tret\n' > "$tmp/e.s"
printf '\t.comm\t_shared,4\n\t.globl\t_f\n_f:\t.word 0\n\tret\n' > "$tmp/f.s"
"$AS" -o "$tmp/e.o" "$tmp/e.s" 2>/dev/null; "$AS" -o "$tmp/f.o" "$tmp/f.s" 2>/dev/null
n=$( (cd "$tmp" && "$LO" e.o f.o) | awk '$1 != $2' | wc -l)
[ "$n" = 0 ] \
	&& ok common "a common symbol does not create a dependency" \
	|| bad common "$n spurious edges from .comm"

# ---- nm is found as a sibling, not through PATH -------------------------
# Same rule as vax11-cc: the tool family is located relative to our own name,
# so this has to work with nothing relevant on PATH at all.
got=$(cd "$tmp" && env -i PATH=/usr/bin:/bin "$LO" a.o b.o 2>&1 | head -1)
case $got in
a.o*) ok sibling "vax11-nm is found beside us with an empty PATH";;
*) bad sibling "[$got]";;
esac

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
