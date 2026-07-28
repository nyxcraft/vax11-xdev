#!/bin/sh
# vax11-universe regression suite.
here=$(cd "$(dirname "$0")" && pwd); BIN=$(cd "$here/../../../bin" && pwd)
U="$BIN/vax11-universe"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

if "$U" --list | grep -q '^bsd43.*4\.3BSD$'; then
	ok list "canonical universes and descriptions are listed"
else
	bad list "bsd43 is missing from --list"
fi

got=$(VAX11_UNIVERSE= "$U" --show)
[ "$got" = unset ] \
	&& ok show "an inactive shell reports unset" \
	|| bad show "reported [$got]"

got=$("$U" 32v -- sh -c 'printf "%s/%s" "$VAX11_UNIVERSE" "$APSIM_KERNEL"')
[ "$got" = 32v/v7 ] \
	&& ok command "one command inherits the canonical tool and apsim settings" \
	|| bad command "got [$got]"

if sh -c 'eval "$("'"$U"'" --emit BSD-4.3)"
	[ "$VAX11_UNIVERSE" = bsd43 ] &&
	[ "$APSIM_KERNEL" = 4.3 ] &&
	[ "${PS1#"[vax11:bsd43] "}" != "$PS1" ]'; then
	ok emit "emitted code sets environment and prompt in the current shell"
else
	bad emit "current-shell activation did not set all values"
fi

if sh -c 'eval "$("'"$U"'" --emit 32v)"
	_vax11_universe sys3
	[ "$VAX11_UNIVERSE" = sys3 ] &&
	[ "$APSIM_KERNEL" = sys3 ]'; then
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

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"
exit "$fail"
