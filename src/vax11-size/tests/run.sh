#!/bin/sh
# vax11-size regression suite.  a.out (both personalities) and ELF, in the
# Berkeley (-B) and System V (-A) reports, across radixes, plus archives.
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
SZ="$BIN/vax11-size" AS="$BIN/vax11-as" OC="$BIN/vax11-objcopy" AR="$BIN/vax11-ar"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# text 8 bytes, data 4, bss 8 -- three different numbers (.lcomm puts _buf in
# the object's own bss), so a swapped column cannot pass by coincidence.
cat > "$tmp/s.s" <<'EOF'
	.globl	_a
	.text
_a:	.word	0
	movl	$7,r0
	.data
	.long	42
	.lcomm	_buf,8
EOF
(cd "$tmp" && "$AS" -o s.o s.s) || exit 1

# ---- 1: Berkeley, the three fields and the total ------------------------
line=$("$SZ" "$tmp/s.o" | tail -1)
t=$(echo "$line" | awk '{print $1}'); d=$(echo "$line" | awk '{print $2}')
b=$(echo "$line" | awk '{print $3}'); dec=$(echo "$line" | awk '{print $4}')
{ [ "$t" = 8 ] && [ "$d" = 4 ] && [ "$b" = 8 ]; } \
	&& ok berkeley "text $t, data $d, bss $b" || bad berkeley "[$line]"

# ---- 2: the total really is the sum -------------------------------------
[ "$((t+d+b))" = "$dec" ] && ok total "dec equals text+data+bss" \
			  || bad total "$t+$d+$b != $dec"

# ---- 3: hex column agrees with the decimal one --------------------------
h=$(echo "$line" | awk '{print $5}')
[ "$(printf '%x' "$dec")" = "$h" ] && ok hex "the hex column matches" \
				   || bad hex "dec $dec, hex $h"

# ---- 4: System V style, one row per section -----------------------------
o=$("$SZ" -A "$tmp/s.o")
{ echo "$o" | grep -q '^\.text' && echo "$o" | grep -q '^Total'; } \
	&& ok sysv "-A lists sections and a total" || bad sysv "-A output wrong"

# ---- 5: -o switches BOTH the segments and the total column to octal ------
# The segments print octal (leading 0); the 4th column is relabelled "oct" and
# carries the total in octal, the way size(1) does -- not a decimal total under
# an octal row.  -x, by contrast, leaves the 4th column "dec"/decimal.
oh=$("$SZ" -o "$tmp/s.o" | head -1 | awk '{print $4}')
ot=$("$SZ" -o "$tmp/s.o" | tail -1 | awk '{print $4}')
{ [ "$oh" = oct ] && [ "$ot" = "$(printf '%o' "$dec")" ]; } \
	&& ok octal "-o relabels the total column 'oct' and prints it in octal" \
	|| bad octal "header [$oh], total [$ot], want oct/$(printf '%o' "$dec")"
xh=$("$SZ" -x "$tmp/s.o" | head -1 | awk '{print $4}')
[ "$xh" = dec ] && ok hexradix "-x keeps the total column decimal ('dec')" \
		|| bad hexradix "-x header 4th column is [$xh], want dec"

# ---- 6: the other a.out personality gives the same sizes ----------------
# The fields are in the same places, but the format is decided differently --
# so this checks the decision, not the arithmetic.
"$OC" -O a.out-sys3 "$tmp/s.o" "$tmp/s3.o" 2>/dev/null
a=$("$SZ" "$tmp/s.o"  | tail -1 | awk '{print $1,$2,$3}')
c=$("$SZ" "$tmp/s3.o" | tail -1 | awk '{print $1,$2,$3}')
[ "$a" = "$c" ] && ok sys3 "System III object reports the same sizes" \
		|| bad sys3 "[$a] vs [$c]"

# ---- 7: ELF Berkeley, every radix, against the host's own size ----------
# a.out states its sizes in the header; ELF has no such fields and they must be
# summed over the section table by flag.  GNU size reads the same file, so the
# sums (and the radix handling of the total columns) can be checked, not
# trusted.  Skipped, not failed, when the sets or a host size are absent.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
norm() { tr -s ' \t' ' ' | sed 's/^ //;s/ *$//'; }
if [ -f "$E" ] && command -v size >/dev/null 2>&1; then
	bok=1
	for r in '' -d -o -x; do
		m=$("$SZ" $r "$E" | tail -1 | norm | sed 's/ [^ ]*$//')
		g=$(size  $r "$E" 2>/dev/null | tail -1 | norm | sed 's/ [^ ]*$//')
		[ "$m" = "$g" ] || { bok=0; echo "   -B $r: mine[$m] host[$g]"; }
	done
	[ "$bok" = 1 ] && ok elf-B "text/data/bss/total identical to host size, all radixes" \
		       || bad elf-B "Berkeley output differs from host size"

	# ---- 8: ELF System V -A against host, every radix --------------------
	# This is the completeness check: -A must list the non-loaded sections
	# (.comment, .ident, .gnu_debuglink) too, and its Total must sum them --
	# so the Total can exceed text+data+bss.  Compared field-for-field to the
	# host, ignoring only column spacing.
	aok=1
	for r in '' -o -x; do
		"$SZ" -A $r "$E" | grep -vE '^section|:$|^$' | norm > "$tmp/m"
		size  -A $r "$E" 2>/dev/null | grep -vE '^section|:$|^$' | norm > "$tmp/g"
		cmp -s "$tmp/m" "$tmp/g" || { aok=0; echo "   -A $r differs:"; diff "$tmp/m" "$tmp/g" | head; }
	done
	[ "$aok" = 1 ] && ok elf-A "every section listed and summed, identical to host size" \
		       || bad elf-A "System V listing differs from host size"

	# ---- 9: -A really does count more than the loaded segments ----------
	# The bug this guards: attributing only the allocated sections, so the
	# Total equals text+data+bss and .comment et al. vanish.
	bsum=$("$SZ" "$E" | tail -1 | awk '{print $4}')
	asum=$("$SZ" -A "$E" | awk '/^Total/{print $2}')
	if "$SZ" -A "$E" | grep -q '^\.comment' && [ "$asum" -gt "$bsum" ]; then
		ok elf-A-sum "-A Total ($asum) includes non-loaded sections, exceeds -B ($bsum)"
	else
		bad elf-A-sum "-A Total $asum vs -B $bsum, or .comment missing"
	fi
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf-B
	printf '%-11s skip  no NetBSD sets fetched\n' elf-A
fi

# ---- 10: archives, member by member -------------------------------------
for f in bsd-portable old-vax sysv-portable sysv1; do
	(cd "$tmp" && "$AR" r -f $f "a-$f.a" s.o >/dev/null 2>&1)
	"$SZ" "$tmp/a-$f.a" | grep -q 's.o)' \
		&& ok "$f" "member reported" || bad "$f" "no member line"
done

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
