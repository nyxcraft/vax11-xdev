#!/bin/sh
# vax11-tsort regression suite.
#
# A topological order is not unique, so most checks assert the PROPERTY the
# output must have -- every edge "a b" places a before b -- rather than exact
# text, the same way the vax11-lorder suite does.
here=$(cd "$(dirname "$0")" && pwd); BIN=$(cd "$here/../../../bin" && pwd)
TS="$BIN/vax11-tsort" LO="$BIN/vax11-lorder" AS="$BIN/vax11-as"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# print any edge whose order the output violates (empty = all respected)
respects() {  # pairs-file  output-file
	while read x y; do
		[ "$x" = "$y" ] && continue
		ix=$(grep -Fxn "$x" "$2" | head -1 | cut -d: -f1)
		iy=$(grep -Fxn "$y" "$2" | head -1 | cut -d: -f1)
		{ [ -n "$ix" ] && [ -n "$iy" ] && [ "$ix" -lt "$iy" ]; } \
			|| echo "$x>$y"
	done < "$1"
}

# ---- 1: the output respects every edge ----------------------------------
printf 'a b\nb c\na c\ne f\nd d\n' > "$tmp/in"
"$TS" < "$tmp/in" > "$tmp/out"
v=$(respects "$tmp/in" "$tmp/out")
[ -z "$v" ] && ok order "every edge a->b puts a before b" || bad order "$v"

# ---- 2: an isolated node (a self-pair) still reaches the output ----------
grep -Fxq d "$tmp/out" \
	&& ok isolated "a self-paired node survives" || bad isolated "d dropped"

# ---- 3: every node appears exactly once ---------------------------------
n=$(sort -u "$tmp/out" | wc -l); m=$(wc -l < "$tmp/out")
{ [ "$n" = "$m" ] && [ "$m" = 6 ]; } \
	&& ok once "each of the 6 nodes printed exactly once" || bad once "$m lines, $n distinct"

# ---- 4: a cycle is reported but still yields a usable order --------------
# libc has cycles; a period build must not stall on them, so tsort names the
# cycle on stderr, prints every node anyway, and exits 0.
printf 'a b\nb c\nc a\n' > "$tmp/cyc"
"$TS" < "$tmp/cyc" > "$tmp/cout" 2> "$tmp/cerr"; rc=$?
{ grep -qi cycle "$tmp/cerr" && [ "$(sort -u "$tmp/cout" | wc -l)" = 3 ] \
  && [ "$rc" = 0 ]; } \
	&& ok cycle "a cycle is named on stderr, all nodes printed, exit 0" \
	|| bad cycle "rc=$rc, stderr/nodes wrong"

# ---- 5: deterministic ---------------------------------------------------
"$TS" < "$tmp/in" > "$tmp/out2"
cmp -s "$tmp/out" "$tmp/out2" \
	&& ok determ "the same input gives the same output" || bad determ "nondeterministic"

# ---- 6: a file argument reads the same as stdin -------------------------
"$TS" "$tmp/in" > "$tmp/outf"
cmp -s "$tmp/out" "$tmp/outf" \
	&& ok filearg "a file argument is read like stdin" || bad filearg "differ"

# ---- 7: the order is valid where the host tsort's is --------------------
# The two need not agree (tie-breaking differs), but both must respect edges.
if command -v tsort >/dev/null 2>&1; then
	v=$(respects "$tmp/in" "$tmp/out")
	[ -z "$v" ] && ok host "a valid topological order, as the host tsort produces" \
		    || bad host "$v"
else
	printf '%-11s skip  no host tsort\n' host
fi

# ---- 8: the lorder | tsort pipeline builds a linkable order -------------
# The whole reason tsort is here: lorder's pairs, sorted, must put every caller
# before what it calls, so a one-pass linker resolves in a single sweep.
printf '\t.globl\t_a\n_a:\t.word 0\n\tcalls\t$0,_b\n\tret\n' > "$tmp/a.s"
printf '\t.globl\t_b\n_b:\t.word 0\n\tcalls\t$0,_c\n\tret\n' > "$tmp/b.s"
printf '\t.globl\t_c\n_c:\t.word 0\n\tret\n' > "$tmp/c.s"
for f in a b c; do "$AS" -o "$tmp/$f.o" "$tmp/$f.s" 2>/dev/null; done
(cd "$tmp" && "$LO" a.o b.o c.o > lp.txt)
(cd "$tmp" && "$TS" < lp.txt > lo.txt)
v=$(respects "$tmp/lp.txt" "$tmp/lo.txt")
[ -z "$v" ] && ok lorder "lorder | vax11-tsort orders every caller before its callee" \
	    || bad lorder "$v"

# ---- 9: an odd number of tokens is rejected -----------------------------
printf 'a b\nc\n' | "$TS" >/dev/null 2>&1 \
	&& bad odd "odd data accepted" || ok odd "an odd number of tokens is rejected"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
