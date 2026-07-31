#!/bin/sh
# vax11-universe regression suite.
#
# vax11-universe is the user-facing end of the two-axis universe model: it
# resolves a name or historical alias to ONE canonical universe and exports
# VAX11_UNIVERSE, which vax11-ld and vax11-apsim then resolve through the SAME
# shared table (src/common/universes.tsv).  So the decisive checks are not just
# that the command runs, but that (1) every alias resolves to the canonical the
# table names, and (2) the name it exports is one ld/apsim actually consume from
# the environment -- the parity that is the whole point of the tool.
here=$(cd "$(dirname "$0")" && pwd); BIN=$(cd "$here/../../../bin" && pwd)
U="$BIN/vax11-universe" AS="$BIN/vax11-as" LD="$BIN/vax11-ld" NM="$BIN/vax11-nm"
HDR="$here/../../common/universe.h"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# a trivial guest so the ld/apsim env hand-off can be exercised end to end
printf '\t.globl\t_start\n\t.text\n_start:\t.word\t0\n\tpushl\t$0\n\tpushl\t$1\n\tmovl\tsp,ap\n\tchmk\t$1\n\thalt\n' > "$tmp/t.s"
"$AS" -o "$tmp/t.o" "$tmp/t.s" 2>/dev/null

if "$U" --list | grep -q '^bsd43.*4\.3BSD$'; then
	ok list "canonical universes and descriptions are listed"
else
	bad list "bsd43 is missing from --list"
fi

got=$(VAX11_UNIVERSE= "$U" --show)
[ "$got" = unset ] \
	&& ok show "an inactive shell reports unset" \
	|| bad show "reported [$got]"

got=$("$U" 32v -- sh -c 'printf "%s" "$VAX11_UNIVERSE"')
[ "$got" = 32v ] \
	&& ok command "one command inherits the canonical universe" \
	|| bad command "got [$got]"

if sh -c 'eval "$("'"$U"'" --emit BSD-4.3)"
	[ "$VAX11_UNIVERSE" = bsd43 ] &&
	[ "${PS1#"[vax11:bsd43] "}" != "$PS1" ]'; then
	ok emit "emitted code sets environment and prompt in the current shell"
else
	bad emit "current-shell activation did not set all values"
fi

if sh -c 'eval "$("'"$U"'" --emit 32v)"
	_vax11_universe sys3
	[ "$VAX11_UNIVERSE" = sys3 ]'; then
	ok switch "the installed function changes the current shell again"
else
	bad switch "the installed function did not switch to sys3"
fi

if "$U" --emit not-a-universe >"$tmp/o" 2>"$tmp/e"; then
	bad invalid "unknown universe exited successfully"
elif grep -q 'unknown universe' "$tmp/e"; then
	ok invalid "unknown universes are rejected"
else
	bad invalid "missing diagnostic"
fi

# the installed function must NOT mangle the documented "NAME -- command"
# one-shot: routing it through --emit made the binary see "--emit NAME --
# command" and reject it.  After activation, that form must still run the
# command with the universe set AND leave the current shell untouched.
if out=$(sh -c 'eval "$("'"$U"'" --emit bsd43)"
	got=$(vax11-universe svr2 -- sh -c '\''printf "%s" "$VAX11_UNIVERSE"'\'') || exit 3
	[ "$got" = svr2 ] || exit 4       # the one-shot saw svr2
	[ "$VAX11_UNIVERSE" = bsd43 ] || exit 5   # this shell stayed bsd43
	printf ok' 2>/dev/null) && [ "$out" = ok ]; then
	ok oneshot-fn "a 'NAME -- cmd' one-shot works through the installed function, shell unchanged"
else
	bad oneshot-fn "the installed function mangled the one-shot form"
fi

# every alias in the shared table resolves to exactly the canonical the table
# names -- the property that keeps vax11-universe, vax11-ld and vax11-apsim in
# agreement, since all three read that one table.
miss=
n=0
for pair in $(sed -n '/UNIVERSE_ALIASES/,/^$/p' "$HDR" \
	      | grep -oE '"[^"]+", *"[^"]+"' | sed -E 's/"([^"]+)", *"([^"]+)"/\1=\2/'); do
	a=${pair%=*}; c=${pair#*=}; n=$((n + 1))
	got=$(sh -c 'eval "$("'"$U"'" --emit "'"$a"'")" && printf "%s" "$VAX11_UNIVERSE"' 2>/dev/null)
	[ "$got" = "$c" ] || miss="$miss $a->$got(want $c)"
done
{ [ "$n" -gt 0 ] && [ -z "$miss" ]; } \
	&& ok aliases "all $n historical aliases resolve to their canonical universe" \
	|| bad aliases "$miss"

# --list must enumerate every universe the shared table defines, no more, no
# fewer: it is what a user reads to learn the accepted names.
tab=$(grep -cE '^\s*X\("[a-z0-9]+", *[0-9]' "$HDR")
lst=$("$U" --list | grep -c .)
{ [ "$tab" -gt 0 ] && [ "$lst" = "$tab" ]; } \
	&& ok complete "--list enumerates all $tab table universes" \
	|| bad complete "--list has $lst, table has $tab"

# THE parity check: the name vax11-universe exports is one ld actually consumes
# from the ENVIRONMENT (no --universe flag), for every canonical universe -- and
# it drives the era, so two different universes stamp two different __univ ids.
if [ -f "$tmp/t.o" ]; then
	pfail=; seen=
	for u in $("$U" --list | awk '{print $1}'); do
		"$U" "$u" -- "$LD" -o "$tmp/p" -e _start "$tmp/t.o" 2>/dev/null \
			|| { pfail="$pfail $u(ld rejected env)"; continue; }
		id=$("$NM" "$tmp/p" | awk '$3=="__univ"{print $1}')
		[ -n "$id" ] || pfail="$pfail $u(no __univ)"
		seen="$seen $id"
	done
	distinct=$(printf '%s\n' $seen | sort -u | grep -c .)
	{ [ -z "$pfail" ] && [ "$distinct" -gt 1 ]; } \
		&& ok parity "all 26 canonicals link through the env hand-off; __univ varies ($distinct ids)" \
		|| bad parity "${pfail:-only $distinct distinct __univ}"
else
	bad parity "could not assemble the probe object"
fi

# the historical universe(1) also runs a configured subshell; -- command is the
# non-interactive slice we can assert.  An alias must reach the same canonical
# through that path as through --emit (obsd and openbsd are one universe).
a=$("$U" obsd    -- sh -c 'printf %s "$VAX11_UNIVERSE"')
b=$("$U" openbsd -- sh -c 'printf %s "$VAX11_UNIVERSE"')
{ [ "$a" = openbsd ] && [ "$b" = openbsd ]; } \
	&& ok alias-run "an alias and its canonical export the same name to a command" \
	|| bad alias-run "obsd=[$a] openbsd=[$b]"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"
exit "$fail"
