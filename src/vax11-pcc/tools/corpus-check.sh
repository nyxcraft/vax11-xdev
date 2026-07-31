#!/bin/sh
# Compare the working vax11-pcc against the frozen reference on every corpus
# input.  Byte-identical assembly is the bar: a change to the compiler that is
# meant to preserve code -- a K&R-to-modern-C source cleanup, a refactor -- must
# not move one instruction, and anything that does is a bug until proven
# otherwise.  The .ref/.err baselines are committed pcc output; regenerate them
# deliberately (tools/corpus/*.ref) only when a codegen change is intended.
here=$(cd "$(dirname "$0")" && pwd)
NEW=${1:-$here/../../../bin/vax11-pcc}
tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
bad=0
for f in "$here"/corpus/c*.c; do
	b=${f%.c}
	"$NEW" < "$f" > "$tmp/n.s" 2>"$tmp/n.err"
	if cmp -s "$tmp/n.s" "$b.ref" && cmp -s "$tmp/n.err" "$b.err"; then
		printf "  %-10s identical\n" "$(basename "$f")"
	else
		printf "  %-10s DIFFERS\n" "$(basename "$f")"
		diff "$b.ref" "$tmp/n.s" | head -6
		bad=1
	fi
done
[ $bad = 0 ] && echo "corpus: all identical" || echo "corpus: DIFFERENCES"
exit $bad
