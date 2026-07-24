#!/bin/sh
# Opcode-coverage report for the a.out probe suite.
#
# Runs the whole probe suite (run.sh) with APSIM_OPCOV set, so every apsim
# invocation records the opcodes it executes (apsim_core.c: OpcovHit).  Then
# reports how many of the ISA's opcodes (defined in common/instrs{,.esc}) the
# tests exercise, and NAMES the ones still uncovered -- the worklist for
# expanding coverage further.
#
# Usage: ./opcov.sh            (auto-locates the tools; runs run.sh)
#        ./opcov.sh -v         (also list the covered opcodes)
set -e
here=$(cd "$(dirname "$0")" && pwd)
common=$(cd "$here/../../common" && pwd)
verbose=${1:-}

cov=$(mktemp)
names=$(mktemp)
trap 'rm -f "$cov" "$names"' EXIT

# Record coverage across the whole suite (APSIM_OPCOV is inherited by every
# apsim the suite launches).  run.sh's pass/fail output is not needed here.
APSIM_OPCOV=$cov "$here/run.sh" >/dev/null 2>&1 || true

# opcode -> mnemonic, normalised to the 3-hex-digit keys apsim dumps (%03x):
# base instrs are 0x00-0xff, the ESCD (G/H/vector) table is 0x1xx.
awk -F'"' '/^OP\(/ {
	name = $2
	rest = $3; sub(/^,[ \t]*/, "", rest); sub(/,.*/, "", rest); sub(/^0x/, "", rest)
	while (length(rest) < 3) rest = "0" rest
	print rest, name
}' "$common/instrs" "$common/instrs.esc" | sort -u > "$names"

hits=$(sort -u "$cov")
total=$(wc -l < "$names")
covered=0
uncov=""
while read -r op name; do
	if printf '%s\n' "$hits" | grep -qx "$op"; then
		covered=$((covered + 1))
		[ "$verbose" = "-v" ] && printf '  +  %s %s\n' "$op" "$name"
	else
		uncov="$uncov $op:$name"
	fi
done < "$names"

pct=$((covered * 100 / total))
echo "opcode coverage: $covered / $total  (${pct}%) exercised by the a.out suite"
echo
echo "uncovered opcodes (expand coverage toward these):"
printf '%s\n' $uncov | sed 's/:/ /' | awk '{printf "  %s %-10s", $1, $2; if (NR%5==0) print ""} END{print ""}'
